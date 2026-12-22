// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "transport/observe_http.h"
#include "transport/observe_retry.h"
#include "wire/observe_envelope.h"

#include <winsock2.h>

#define SECURITY_WIN32
#include <schannel.h>
#include <security.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <future>
#include <iterator>
#include <string>

namespace {

using namespace observe::transport;
using namespace std::chrono_literals;

constexpr auto kProjectKey = "private-loopback-project-key";
const auto kAuth = observe::wire::build_auth_header(kProjectKey, "observe-godot", "1.0");

class Socket {
public:
	explicit Socket(SOCKET value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) : value_(value) {
		REQUIRE(value_ != INVALID_SOCKET);
		const DWORD timeout = 4000;
		for (int option : {SO_RCVTIMEO, SO_SNDTIMEO}) {
			REQUIRE(setsockopt(value_, SOL_SOCKET, option, reinterpret_cast<const char *>(&timeout),
							   sizeof(timeout)) == 0);
		}
	}
	Socket(const Socket &) = delete;
	Socket &operator=(const Socket &) = delete;
	~Socket() {
		close();
	}

	void close() {
		if (value_ != INVALID_SOCKET) {
			closesocket(value_);
			value_ = INVALID_SOCKET;
		}
	}

	SOCKET get() const {
		return value_;
	}

	bool readable(long seconds) const {
		fd_set read_set{};
		FD_SET(value_, &read_set);
		timeval timeout{seconds, 0};
		const int result = select(0, &read_set, nullptr, nullptr, &timeout);
		REQUIRE(result != SOCKET_ERROR);
		return result != 0;
	}

	void write(std::string_view bytes) const {
		while (!bytes.empty()) {
			const int count = ::send(value_, bytes.data(), static_cast<int>(bytes.size()), 0);
			REQUIRE(count > 0);
			bytes.remove_prefix(count);
		}
	}

	std::string read(bool allow_peer_close = false) const {
		std::array<char, 8192> buffer;
		const int count = recv(value_, buffer.data(), static_cast<int>(buffer.size()), 0);
		if (allow_peer_close &&
			(count == 0 || (count == SOCKET_ERROR && WSAGetLastError() == WSAECONNRESET))) {
			return {};
		}
		REQUIRE(count > 0);
		return {buffer.data(), static_cast<std::size_t>(count)};
	}

private:
	SOCKET value_;
};

class Winsock {
public:
	Winsock() {
		WSADATA data{};
		REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
	}
	~Winsock() {
		WSACleanup();
	}
};

struct Loopback {
	Winsock winsock;
	Socket listener;
	HttpRequest request;
	std::atomic<bool> cancel{false};
	std::shared_ptr<HttpTransportAdapter> adapter = get_default_http_adapter();

	explicit Loopback(bool listening = true) {
		REQUIRE(adapter != nullptr);
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		int size = sizeof(address);
		REQUIRE(bind(listener.get(), reinterpret_cast<sockaddr *>(&address), size) == 0);
		REQUIRE(getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address), &size) == 0);
		if (listening) {
			REQUIRE(listen(listener.get(), SOMAXCONN) == 0);
		}
		request.url = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) +
					  observe::wire::build_envelope_path("loopback");
		request.headers = {{"Content-Type", "application/x-sentry-envelope"},
						   {"X-Sentry-Auth", kAuth},
						   {"User-Agent", "observe-godot/1.0"}};
		std::ifstream input(OBSERVE_WIRE_FIXTURES_DIR "/event_with_attachment.envelope",
							std::ios::binary);
		request.body.assign(std::istreambuf_iterator<char>(input), {});
		REQUIRE_FALSE(request.body.empty());
		request.timeout_ms = 5000;
	}

	std::future<HttpResponse> start() {
		return std::async(std::launch::async, [this] { return adapter->send(request, cancel); });
	}

	Socket accept_client() const {
		REQUIRE(listener.readable(4));
		return Socket(accept(listener.get(), nullptr, nullptr));
	}

	std::string read_post_prefix(const Socket &client) const {
		std::string bytes;
		std::size_t split;
		while ((split = bytes.find("\r\n\r\n")) == std::string::npos) {
			bytes += client.read();
			REQUIRE(bytes.size() < 65536);
		}
		const std::string headers = bytes.substr(0, split);
		CHECK(headers.starts_with("POST /api/loopback/envelope/ HTTP/"));
		CHECK(headers.find("X-Sentry-Auth: " + kAuth) != std::string::npos);
		bytes.erase(0, split + 4);
		if (bytes.empty() && !request.body.empty()) {
			bytes = client.read();
		}
		return bytes;
	}

	void read_post(const Socket &client) const {
		auto bytes = read_post_prefix(client);
		while (bytes.size() < request.body.size()) {
			bytes += client.read();
		}
		CHECK(std::vector<uint8_t>(bytes.begin(), bytes.end()) == request.body);
	}

	HttpResponse exchange(std::string_view reply) {
		auto result = start();
		auto client = accept_client();
		read_post(client);
		client.write(reply);
		return result.get();
	}
};

void check_result(const HttpResponse &response, int status) {
	INFO(response.diagnostic);
	CHECK(response.request_transmitted);
	CHECK(response.status_code == status);
	CHECK_FALSE(response.network_error);
	CHECK_FALSE(response.tls_error);
	CHECK_FALSE(response.timed_out);
	CHECK_FALSE(response.cancelled);
	CHECK(response.diagnostic.empty());
}

void check_failure(const HttpResponse &response) {
	INFO(response.diagnostic);
	CHECK(response.timed_out + response.network_error + response.tls_error + response.cancelled ==
		  1);
	CHECK_FALSE(response.diagnostic.empty());
	CHECK(response.diagnostic.find(kProjectKey) == std::string::npos);
	CHECK(response.diagnostic.find(kAuth) == std::string::npos);
	CHECK(response.diagnostic.find("X-Sentry-Auth") == std::string::npos);
}

} // namespace

TEST_CASE("Windows posts one complete envelope and returns binary data and repeated headers") {
	Loopback server;
	using namespace std::string_literals;
	const auto response = server.exchange(
		"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 3\r\nRetry-After: 3\r\n"
		"X-Sentry-Rate-Limits: 2:error:project\r\nX-Sentry-Rate-Limits: 10:session:project\r\n\r\na\0b"s);
	check_result(response, 200);
	CHECK_FALSE(response.response_truncated);
	CHECK(response.body == std::vector<uint8_t>{'a', 0, 'b'});
	const HttpHeaderList expected{{"Connection", "close"},
								  {"Content-Length", "3"},
								  {"Retry-After", "3"},
								  {"X-Sentry-Rate-Limits", "2:error:project"},
								  {"X-Sentry-Rate-Limits", "10:session:project"}};
	CHECK(response.headers == expected);
	CHECK(compute_rate_limit_delay_seconds(response.headers, {}, 0) == 10.0);
	CHECK_FALSE(server.listener.readable(0));
}

TEST_CASE("Redirects return the original status and Location without contacting the target") {
	Loopback server;
	Loopback target;
	for (int status : {302, 307, 308}) {
		CAPTURE(status);
		const auto response = server.exchange("HTTP/1.1 " + std::to_string(status) +
											  " Redirect\r\nLocation: " + target.request.url +
											  "\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
		check_result(response, status);
		const auto location = std::make_pair(std::string("Location"), target.request.url);
		CHECK(std::find(response.headers.begin(), response.headers.end(), location) !=
			  response.headers.end());
		CHECK_FALSE(target.listener.readable(0));
	}
}

TEST_CASE("Only excess data marks the bounded response truncated") {
	Loopback server;
	CHECK(server.request.max_response_bytes == 65536);
	for (std::size_t cap : {65536, 8192, 7, 0}) {
		server.request.max_response_bytes = cap;
		for (bool extra : {false, true}) {
			CAPTURE(cap);
			CAPTURE(extra);
			const auto size = cap + extra;
			const auto response = server.exchange(
				"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(size) +
				"\r\n\r\n" + std::string(size, 'x'));
			check_result(response, 200);
			CHECK(response.body == std::vector<uint8_t>(cap, 'x'));
			CHECK(response.response_truncated == extra);
		}
	}
}

TEST_CASE("A streaming response stops at the first byte past the cap without awaiting EOF") {
	Loopback server;
	server.request.max_response_bytes = 3;
	auto response = server.exchange(
		"HTTP/1.1 429 Busy\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n2\r\ncd\r\n");
	check_result(response, 429);
	CHECK(response.response_truncated);
	CHECK(response.body == std::vector<uint8_t>{'a', 'b', 'c'});
}

TEST_CASE("Successful reads cannot restart the total attempt deadline") {
	Loopback server;
	server.request.timeout_ms = 750;
	const auto start = std::chrono::steady_clock::now();
	auto result = server.start();
	auto client = server.accept_client();
	server.read_post(client);
	client.write("HTTP/1.1 503 Busy\r\nContent-Length: 99999\r\n\r\n");
	for (int i = 0; i < 8 && result.wait_for(200ms) == std::future_status::timeout; ++i) {
		client.write("part");
	}
	const auto response = result.get();
	CHECK(std::chrono::steady_clock::now() - start < 1750ms);
	check_failure(response);
	CHECK(response.timed_out);
	CHECK(response.status_code == 503);
	CHECK(response.request_transmitted);
}

TEST_CASE("A stalled response respects the overall deadline after transmission") {
	Loopback server;
	server.request.timeout_ms = 750;
	const auto start = std::chrono::steady_clock::now();
	auto result = server.start();
	auto client = server.accept_client();
	server.read_post(client);
	const auto response = result.get();
	CHECK(std::chrono::steady_clock::now() - start < 1750ms);
	check_failure(response);
	CHECK(response.timed_out);
	CHECK(response.request_transmitted);
}

TEST_CASE("Cancelling pending receives and reads closes only that request") {
	Loopback server;
	for (bool after_headers : {false, true}) {
		CAPTURE(after_headers);
		auto result = server.start();
		auto client = server.accept_client();
		server.read_post(client);
		if (after_headers) {
			client.write("HTTP/1.1 429 Busy\r\nContent-Length: 100\r\n\r\na");
		}
		REQUIRE(result.wait_for(100ms) == std::future_status::timeout);
		const auto start = std::chrono::steady_clock::now();
		server.cancel.store(true);
		const auto response = result.get();
		CHECK(std::chrono::steady_clock::now() - start < 250ms);
		check_failure(response);
		CHECK(response.cancelled);
		CHECK(response.request_transmitted);
		CHECK(response.status_code == (after_headers ? 429 : 0));
		server.cancel.store(false);
	}
	check_result(server.exchange("HTTP/1.1 202 OK\r\nContent-Length: 0\r\n\r\n"), 202);
}

TEST_CASE("Precancelled requests and malformed input never reach the server") {
	Loopback server;
	server.cancel.store(true);
	auto result = server.adapter->send(server.request, server.cancel);
	check_failure(result);
	CHECK(result.cancelled);
	CHECK_FALSE(result.request_transmitted);
	server.cancel.store(false);
	auto reject = [&](const HttpRequest &request) {
		const auto failure = server.adapter->send(request, server.cancel);
		check_failure(failure);
		CHECK(failure.network_error);
		CHECK_FALSE(failure.request_transmitted);
	};
	const auto &url = server.request.url;
	const std::vector<std::string> invalid_urls{"",
												"ftp" + url.substr(4),
												"http://user@" + url.substr(7),
												"http://127.0.0.1:99999/",
												url + '\0',
												url + '\xff',
												url + '\x01',
												url + "#fragment",
												url + "../wrong"};
	for (const auto &invalid : invalid_urls) {
		CAPTURE(invalid);
		auto request = server.request;
		request.url = invalid;
		reject(request);
	}
	for (const auto &bad_header : HttpHeaderList{{"Invalid", "bad\r\nInjected: value"},
												 {"Bad Name", "value"},
												 {"Invalid", "value\x01"}}) {
		auto request = server.request;
		request.headers.push_back(bad_header);
		reject(request);
	}
	CHECK_FALSE(server.listener.readable(0));
}

TEST_CASE("A blocked upload never marks a partial POST transmitted") {
	Loopback server;
	const int window = 8192;
	REQUIRE(setsockopt(server.listener.get(), SOL_SOCKET, SO_RCVBUF,
					   reinterpret_cast<const char *>(&window), sizeof(window)) == 0);
	server.request.body.resize(16 * 1024 * 1024, 'x');
	server.request.timeout_ms = 750;
	const auto start = std::chrono::steady_clock::now();
	auto result = server.start();
	auto client = server.accept_client();
	const auto prefix = server.read_post_prefix(client);
	REQUIRE_FALSE(prefix.empty());
	REQUIRE(prefix.size() < server.request.body.size());
	CHECK(std::equal(prefix.begin(), prefix.end(), server.request.body.begin(),
					 [](uint8_t a, uint8_t b) { return a == b; }));
	REQUIRE(result.wait_for(100ms) == std::future_status::timeout);

	HttpResponse response;
	SUBCASE("Cancellation") {
		const auto cancelled = std::chrono::steady_clock::now();
		server.cancel.store(true);
		response = result.get();
		CHECK(std::chrono::steady_clock::now() - cancelled < 250ms);
		CHECK(response.cancelled);
	}
	SUBCASE("Timeout") {
		response = result.get();
		CHECK(std::chrono::steady_clock::now() - start < 1750ms);
		CHECK(response.timed_out);
	}
	SUBCASE("Peer disconnect") {
		client.close();
		response = result.get();
		CHECK(response.network_error);
	}
	SUBCASE("Malformed response during upload") {
		client.write("HTTP/1.1 invalid\r\n\r\n");
		client.close();
		response = result.get();
		CHECK(response.network_error);
	}
	check_failure(response);
	CHECK_FALSE(response.request_transmitted);
	CHECK(response.status_code == 0);
	CHECK_FALSE(server.listener.readable(0));
	// The close callback may still be pending while the caller releases the inputs.
	server.request = {};
	server.adapter.reset();
}

TEST_CASE("A peer disconnect after a multi-write upload never causes an adapter replay") {
	Loopback server;
	server.request.body.resize(32769, 'x');
	auto result = server.start();
	{
		auto client = server.accept_client();
		server.read_post(client);
	}
	const auto response = result.get();
	check_failure(response);
	CHECK(response.network_error);
	CHECK(response.request_transmitted);
	CHECK_FALSE(server.listener.readable(0));
}

TEST_CASE("Connection refused is a network failure before transmission") {
	Loopback server(false);
	const auto response = server.adapter->send(server.request, server.cancel);
	check_failure(response);
	CHECK(response.network_error);
	CHECK_FALSE(response.request_transmitted);
}

namespace {

// Generate a one-use Schannel server identity. Delete its test key and never add trust.
struct SelfSignedServer {
	std::wstring container = L"observe-http-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
							 std::to_wstring(GetTickCount64());
	bool created = false;
	HCRYPTPROV provider{};
	HCRYPTKEY key{};
	PCCERT_CONTEXT certificate{};
	CredHandle credentials{};
	CtxtHandle context{};

	SelfSignedServer() {
		SecInvalidateHandle(&credentials);
		SecInvalidateHandle(&context);
	}

	~SelfSignedServer() {
		if (SecIsValidHandle(&context)) {
			DeleteSecurityContext(&context);
		}
		if (SecIsValidHandle(&credentials)) {
			FreeCredentialsHandle(&credentials);
		}
		if (certificate) {
			CertFreeCertificateContext(certificate);
		}
		if (key) {
			CryptDestroyKey(key);
		}
		if (provider) {
			CryptReleaseContext(provider, 0);
		}
		if (created) {
			CryptAcquireContextW(&provider, container.c_str(), nullptr, PROV_RSA_AES,
								 CRYPT_DELETEKEYSET);
		}
	}

	void initialize() {
		REQUIRE(CryptAcquireContextW(&provider, container.c_str(), nullptr, PROV_RSA_AES,
									 CRYPT_NEWKEYSET));
		created = true;
		REQUIRE(CryptGenKey(provider, AT_KEYEXCHANGE, 2048U << 16, &key));

		BYTE name[128]{};
		CERT_NAME_BLOB subject{sizeof(name), name};
		REQUIRE(CertStrToNameW(X509_ASN_ENCODING, L"CN=127.0.0.1", CERT_X500_NAME_STR, nullptr,
							   name, &subject.cbData, nullptr));
		char algorithm[] = szOID_RSA_SHA256RSA;
		CRYPT_ALGORITHM_IDENTIFIER signature{algorithm, {}};
		CRYPT_KEY_PROV_INFO info{};
		info.pwszContainerName = container.data();
		info.dwProvType = PROV_RSA_AES;
		info.dwKeySpec = AT_KEYEXCHANGE;
		certificate = CertCreateSelfSignCertificate(provider, &subject, 0, &info, &signature,
													nullptr, nullptr, nullptr);
		REQUIRE(certificate != nullptr);
		REQUIRE(CryptDestroyKey(key));
		key = 0;
		REQUIRE(CryptReleaseContext(provider, 0));
		provider = 0;

		SCHANNEL_CRED config{};
		config.dwVersion = SCHANNEL_CRED_VERSION;
		config.cCreds = 1;
		config.paCred = &certificate;
		config.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER;
		wchar_t package[] = UNISP_NAME_W;
		REQUIRE(AcquireCredentialsHandleW(nullptr, package, SECPKG_CRED_INBOUND, nullptr, &config,
										  nullptr, nullptr, &credentials, nullptr) == SEC_E_OK);
	}

	void handshake(const Socket &client) {
		std::string input;
		bool sent_certificate = false;
		SECURITY_STATUS status = SEC_I_CONTINUE_NEEDED;
		while (status != SEC_E_OK) {
			if (input.empty() || status == SEC_E_INCOMPLETE_MESSAGE) {
				// The client can reject our certificate during negotiation or after it.
				const auto data = client.read(sent_certificate);
				if (data.empty()) {
					return;
				}
				input += data;
			}
			SecBuffer incoming[]{{static_cast<ULONG>(input.size()), SECBUFFER_TOKEN, input.data()},
								 {0, SECBUFFER_EMPTY, nullptr}};
			SecBufferDesc in{SECBUFFER_VERSION, 2, incoming};
			std::array<char, 32768> token{};
			std::array<char, 256> alert{};
			SecBuffer outgoing[]{{token.size(), SECBUFFER_TOKEN, token.data()},
								 {alert.size(), SECBUFFER_ALERT, alert.data()}};
			SecBufferDesc out{SECBUFFER_VERSION, 2, outgoing};
			ULONG attributes{};
			status =
				AcceptSecurityContext(&credentials, SecIsValidHandle(&context) ? &context : nullptr,
									  &in, ASC_REQ_STREAM | ASC_REQ_CONFIDENTIALITY,
									  SECURITY_NATIVE_DREP, &context, &out, &attributes, nullptr);
			if (status == SEC_E_INCOMPLETE_MESSAGE) {
				continue;
			}
			if (sent_certificate && status == SEC_E_ILLEGAL_MESSAGE) {
				// A fatal TLS alert can end the handshake before the client sends its key exchange.
				return;
			}
			REQUIRE((status == SEC_I_CONTINUE_NEEDED || status == SEC_E_OK));
			const std::string_view reply(token.data(), outgoing[0].cbBuffer);
			if (!sent_certificate) {
				const std::string_view der(
					reinterpret_cast<const char *>(certificate->pbCertEncoded),
					certificate->cbCertEncoded);
				REQUIRE(reply.find(der) != std::string_view::npos);
				sent_certificate = true;
			}
			client.write(reply);
			const auto extra = incoming[1].BufferType == SECBUFFER_EXTRA ? incoming[1].cbBuffer : 0;
			input.erase(0, input.size() - extra);
		}
	}
};

} // namespace

TEST_CASE("A self-signed HTTPS endpoint fails TLS verification before any POST") {
	SelfSignedServer tls;
	tls.initialize();
	Loopback server;
	server.request.url.replace(0, 4, "https");
	auto result = server.start();
	auto client = server.accept_client();
	tls.handshake(client);
	const auto response = result.get();
	check_failure(response);
	CHECK(response.tls_error);
	CHECK_FALSE(response.request_transmitted);
	CHECK(response.body.empty());
	CHECK(response.status_code == 0);
}
