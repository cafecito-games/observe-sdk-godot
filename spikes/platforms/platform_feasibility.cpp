// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT
//
// Feasibility prototype: CSPRNG, atomic durable file replace, and
// platform HttpTransportAdapter behavior (background thread, disabled redirects,
// bounded response cap, timeout, and prompt cancellation).

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <Security/SecRandom.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#endif

#if defined(OBSERVE_SPIKE_WITH_CURL)
#include <curl/curl.h>
#endif

namespace observe_spike {

bool fill_csprng(uint8_t *buf, size_t len) {
#if defined(__APPLE__)
	return SecRandomCopyBytes(kSecRandomDefault, len, buf) == errSecSuccess;
#elif defined(__linux__)
	size_t offset = 0;
	bool use_urandom = false;
	while (offset < len && !use_urandom) {
#if defined(SYS_getrandom)
		long r = syscall(SYS_getrandom, buf + offset, len - offset, 0);
		if (r > 0) {
			offset += static_cast<size_t>(r);
			continue;
		}
		if (r == -1 && errno == EINTR) {
			continue;
		}
		if (r == -1 && errno == ENOSYS) {
			use_urandom = true;
			break;
		}
		return false;
#else
		use_urandom = true;
#endif
	}
	if (!use_urandom) {
		return offset == len;
	}
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	while (offset < len) {
		ssize_t r = read(fd, buf + offset, len - offset);
		if (r > 0) {
			offset += static_cast<size_t>(r);
			continue;
		}
		if (r == -1 && errno == EINTR) {
			continue;
		}
		close(fd);
		return false;
	}
	close(fd);
	return true;
#else
	(void)buf;
	(void)len;
	return false;
#endif
}

std::string to_hex_lower(const uint8_t *data, size_t len) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(len * 2);
	for (size_t i = 0; i < len; ++i) {
		out[i * 2] = kHex[(data[i] >> 4) & 0xF];
		out[i * 2 + 1] = kHex[data[i] & 0xF];
	}
	return out;
}

bool sync_fd_durable(int fd) {
#if defined(__APPLE__)
	if (fcntl(fd, F_FULLFSYNC) == 0) {
		return true;
	}
	if (errno == ENOTSUP || errno == EINVAL) {
		return fsync(fd) == 0;
	}
	return false;
#else
	return fsync(fd) == 0;
#endif
}

bool atomic_write_durable(const std::filesystem::path &target, const uint8_t *data, size_t size, std::string &err_out) {
	std::filesystem::path dir = target.parent_path();
	if (dir.empty()) {
		dir = ".";
	}

	uint8_t rand_bytes[16];
	if (!fill_csprng(rand_bytes, sizeof(rand_bytes))) {
		err_out = "csprng_failed";
		return false;
	}
	std::filesystem::path tmp_path = dir / (".tmp-" + to_hex_lower(rand_bytes, sizeof(rand_bytes)));

	int fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		err_out = std::string("open_tmp_failed: ") + std::strerror(errno);
		return false;
	}

	size_t written = 0;
	while (written < size) {
		ssize_t n = write(fd, data + written, size - written);
		if (n > 0) {
			written += static_cast<size_t>(n);
			continue;
		}
		if (n == -1 && errno == EINTR) {
			continue;
		}
		err_out = std::string("write_failed: ") + std::strerror(errno);
		close(fd);
		unlink(tmp_path.c_str());
		return false;
	}

	if (!sync_fd_durable(fd)) {
		err_out = std::string("fsync_file_failed: ") + std::strerror(errno);
		close(fd);
		unlink(tmp_path.c_str());
		return false;
	}
	if (close(fd) != 0) {
		err_out = std::string("close_failed: ") + std::strerror(errno);
		unlink(tmp_path.c_str());
		return false;
	}

	if (rename(tmp_path.c_str(), target.c_str()) != 0) {
		err_out = std::string("rename_failed: ") + std::strerror(errno);
		unlink(tmp_path.c_str());
		return false;
	}

	int dir_fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir_fd < 0) {
		err_out = std::string("open_dir_failed: ") + std::strerror(errno);
		return false;
	}
	bool dir_synced = sync_fd_durable(dir_fd);
	int saved_errno = errno;
	close(dir_fd);
	if (!dir_synced) {
		err_out = std::string("fsync_dir_failed: ") + std::strerror(saved_errno);
		return false;
	}
	return true;
}

#if defined(OBSERVE_SPIKE_WITH_CURL)
enum class HttpErr { Ok, Timeout, Cancelled, ResponseTooLarge, Network };

struct HttpResponse {
	HttpErr err = HttpErr::Ok;
	long status = 0;
	std::vector<uint8_t> body;
	bool truncated = false;
};

struct WriteCtx {
	std::vector<uint8_t> *body;
	size_t cap;
	bool overflowed = false;
};

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
	auto *ctx = static_cast<WriteCtx *>(userdata);
	size_t total = size * nmemb;
	if (ctx->body->size() + total > ctx->cap) {
		size_t remaining = ctx->cap - ctx->body->size();
		if (remaining > 0) {
			ctx->body->insert(ctx->body->end(), reinterpret_cast<uint8_t *>(ptr),
					reinterpret_cast<uint8_t *>(ptr) + remaining);
		}
		ctx->overflowed = true;
		return 0; // Abort transfer cleanly with CURLE_WRITE_ERROR.
	}
	ctx->body->insert(ctx->body->end(), reinterpret_cast<uint8_t *>(ptr),
			reinterpret_cast<uint8_t *>(ptr) + total);
	return total;
}

static int progress_cb(void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
	auto *cancel = static_cast<std::atomic<bool> *>(clientp);
	return cancel->load(std::memory_order_relaxed) ? 1 : 0;
}

HttpResponse curl_post(const std::string &url, const std::string &auth_header, const std::string &payload,
		long timeout_ms, size_t max_response_bytes, std::atomic<bool> &cancel_flag) {
	HttpResponse resp;
	CURL *curl = curl_easy_init();
	if (!curl) {
		resp.err = HttpErr::Network;
		return resp;
	}

	struct curl_slist *headers = nullptr;
	headers = curl_slist_append(headers, "Content-Type: application/x-sentry-envelope");
	headers = curl_slist_append(headers, ("X-Sentry-Auth: " + auth_header).c_str());

	WriteCtx wctx{&resp.body, max_response_bytes, false};

	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_POST, 1L);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.data());
	curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L); // Redirects strictly disabled.
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L); // Strict TLS verify.
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L); // Thread-safe.
	curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wctx);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel_flag);

	CURLcode rc = curl_easy_perform(curl);
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);

	if (rc == CURLE_OK) {
		resp.err = HttpErr::Ok;
	} else if (rc == CURLE_ABORTED_BY_CALLBACK && cancel_flag.load(std::memory_order_relaxed)) {
		resp.err = HttpErr::Cancelled;
	} else if (rc == CURLE_WRITE_ERROR && wctx.overflowed) {
		resp.err = HttpErr::ResponseTooLarge;
		resp.truncated = true;
	} else if (rc == CURLE_OPERATION_TIMEDOUT) {
		resp.err = HttpErr::Timeout;
	} else {
		resp.err = HttpErr::Network;
	}

	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return resp;
}
#endif

} // namespace observe_spike

int main(int argc, char **argv) {
	using namespace observe_spike;
	(void)argc;
	(void)argv;

	// 1. CSPRNG test.
	uint8_t a[16], b[16];
	if (!fill_csprng(a, sizeof(a)) || !fill_csprng(b, sizeof(b))) {
		std::cerr << "FAIL: CSPRNG failed\n";
		return 1;
	}
	if (std::memcmp(a, b, sizeof(a)) == 0) {
		std::cerr << "FAIL: CSPRNG returned identical IDs\n";
		return 1;
	}
	std::cout << "PASS: CSPRNG id1=" << to_hex_lower(a, 16) << " id2=" << to_hex_lower(b, 16) << "\n";

	// 2. Atomic durable file write/replace test.
	auto tmp_dir = std::filesystem::temp_directory_path() / ("observe_spike_" + to_hex_lower(a, 8));
	std::filesystem::create_directories(tmp_dir);
	auto target = tmp_dir / "envelope-0001.env";
	std::string err;
	const std::string v1 = "{\"v\":1}\n";
	const std::string v2 = "{\"v\":2,\"ok\":true}\n";
	if (!atomic_write_durable(target, reinterpret_cast<const uint8_t *>(v1.data()), v1.size(), err)) {
		std::cerr << "FAIL: atomic_write v1: " << err << "\n";
		return 1;
	}
	if (!atomic_write_durable(target, reinterpret_cast<const uint8_t *>(v2.data()), v2.size(), err)) {
		std::cerr << "FAIL: atomic_write v2: " << err << "\n";
		return 1;
	}
	struct stat st{};
	if (stat(target.c_str(), &st) != 0 || (st.st_mode & 0777) != 0600 ||
			static_cast<size_t>(st.st_size) != v2.size()) {
		std::cerr << "FAIL: unexpected stat mode/size\n";
		return 1;
	}
	size_t file_count = 0;
	for (const auto &entry : std::filesystem::directory_iterator(tmp_dir)) {
		(void)entry;
		++file_count;
	}
	std::filesystem::remove_all(tmp_dir);
	if (file_count != 1) {
		std::cerr << "FAIL: leftover tmp files in dir (count=" << file_count << ")\n";
		return 1;
	}
	std::cout << "PASS: atomic_write_durable (mode=0600, atomic replace, dir fsync, 0 orphan tmps)\n";

#if defined(OBSERVE_SPIKE_WITH_CURL)
	if (argc >= 2) {
		std::string base_url = argv[1];
		curl_global_init(CURL_GLOBAL_DEFAULT);

		// 3a. Normal background POST to /api/proj1/envelope/.
		{
			std::atomic<bool> cancel{false};
			HttpResponse r;
			std::thread worker([&]() {
				r = curl_post(base_url + "/api/proj1/envelope/", "Sentry sentry_version=7, sentry_key=testkey",
						"{\"event_id\":\"abc\"}\n", 5000, 65536, cancel);
			});
			worker.join();
			if (r.err != HttpErr::Ok || r.status != 200) {
				std::cerr << "FAIL: normal POST status=" << r.status << "\n";
				return 1;
			}
			std::cout << "PASS: background POST 200 OK (" << r.body.size() << " bytes)\n";
		}

		// 3b. Redirect disabled (302 must NOT follow).
		{
			std::atomic<bool> cancel{false};
			HttpResponse r = curl_post(base_url + "/redirect", "Sentry sentry_key=secret", "{}", 5000, 65536, cancel);
			if (r.err != HttpErr::Ok || r.status != 302) {
				std::cerr << "FAIL: redirect test status=" << r.status << "\n";
				return 1;
			}
			std::cout << "PASS: redirect disabled (returned 302 directly without forwarding auth)\n";
		}

		// 3c. Bounded response cap (server sends 128 KiB, cap is 64 KiB).
		{
			std::atomic<bool> cancel{false};
			HttpResponse r = curl_post(base_url + "/oversize", "Sentry sentry_key=testkey", "{}", 5000, 65536, cancel);
			if (r.err != HttpErr::ResponseTooLarge || r.body.size() != 65536 || !r.truncated) {
				std::cerr << "FAIL: oversize test err=" << static_cast<int>(r.err) << " size=" << r.body.size() << "\n";
				return 1;
			}
			std::cout << "PASS: bounded response cap aborted cleanly at 65536 bytes\n";
		}

		// 3d. Prompt cancellation on slow endpoint.
		{
			std::atomic<bool> cancel{false};
			HttpResponse r;
			auto t0 = std::chrono::steady_clock::now();
			std::thread worker([&]() {
				r = curl_post(base_url + "/slow", "Sentry sentry_key=testkey", "{}", 10000, 65536, cancel);
			});
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			cancel.store(true, std::memory_order_relaxed);
			worker.join();
			auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::steady_clock::now() - t0).count();
			if (r.err != HttpErr::Cancelled || ms > 1500) {
				std::cerr << "FAIL: cancel test err=" << static_cast<int>(r.err) << " ms=" << ms << "\n";
				return 1;
			}
			std::cout << "PASS: prompt cancellation in " << ms << "ms (timeout was 10000ms)\n";
		}

		// 3e. Per-attempt timeout.
		{
			std::atomic<bool> cancel{false};
			auto t0 = std::chrono::steady_clock::now();
			HttpResponse r = curl_post(base_url + "/slow", "Sentry sentry_key=testkey", "{}", 300, 65536, cancel);
			auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::steady_clock::now() - t0).count();
			if (r.err != HttpErr::Timeout) {
				std::cerr << "FAIL: timeout test err=" << static_cast<int>(r.err) << "\n";
				return 1;
			}
			std::cout << "PASS: timeout enforced in " << ms << "ms\n";
		}

		curl_global_cleanup();
	}
#endif
	return 0;
}
