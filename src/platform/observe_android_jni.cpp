// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_android_jni.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace observe::platform {

namespace {

constexpr std::size_t kMaxCachedDiscoveredArtifacts = 256U;
constexpr std::size_t kMaxMetadataJsonBytes = 65536U;
constexpr std::size_t kMaxPathBytes = 4096U;
constexpr auto kCancelPollInterval = std::chrono::milliseconds(10);

struct BridgeState {
	std::mutex mutex;
	AndroidBridgeSnapshot snapshot;
	AndroidBridgeCallbacks callbacks;
	AndroidBridgeStateObserver state_observer;
};

BridgeState &bridge_state() {
	static BridgeState state;
	return state;
}

std::atomic<int64_t> &next_http_request_id() {
	static std::atomic<int64_t> counter{1};
	return counter;
}

bool ascii_iequals(std::string_view left, std::string_view right) noexcept {
	if (left.size() != right.size()) {
		return false;
	}
	for (std::size_t index = 0; index < left.size(); ++index) {
		const unsigned char lc = static_cast<unsigned char>(left[index]);
		const unsigned char rc = static_cast<unsigned char>(right[index]);
		if (std::tolower(lc) != std::tolower(rc)) {
			return false;
		}
	}
	return true;
}

class DelegatingAndroidHttpAdapter final : public transport::HttpTransportAdapter {
public:
	DelegatingAndroidHttpAdapter(AndroidHttpInvokeFn invoke_fn, AndroidHttpCancelFn cancel_fn)
		: invoke_fn_(std::move(invoke_fn)), cancel_fn_(std::move(cancel_fn)) {}

	[[nodiscard]] transport::HttpResponse send(const transport::HttpRequest &request,
											   const std::atomic<bool> &cancel_flag) override {
		if (cancel_flag.load(std::memory_order_acquire)) {
			transport::HttpResponse response;
			response.cancelled = true;
			response.diagnostic = "Request cancelled before dispatch";
			return response;
		}
		if (!invoke_fn_) {
			transport::HttpResponse response;
			response.network_error = true;
			response.diagnostic = "Android HTTP bridge invoker is unavailable";
			return response;
		}

		const int64_t request_id = next_http_request_id().fetch_add(1, std::memory_order_relaxed);
		std::mutex watcher_mutex;
		std::condition_variable watcher_cv;
		bool finished = false;
		bool cancel_forwarded = false;

		std::thread cancel_watcher;
		if (cancel_fn_) {
			cancel_watcher = std::thread([this, request_id, &cancel_flag, &watcher_mutex,
										  &watcher_cv, &finished, &cancel_forwarded]() {
				std::unique_lock<std::mutex> lock(watcher_mutex);
				while (!finished) {
					if (cancel_flag.load(std::memory_order_acquire)) {
						cancel_forwarded = true;
						lock.unlock();
						try {
							cancel_fn_(request_id);
						} catch (...) {
							// Never terminate from a background cancellation callback.
						}
						return;
					}
					watcher_cv.wait_for(lock, kCancelPollInterval);
				}
			});
		}

		AndroidNativeHttpResult native_result;
		try {
			native_result = invoke_fn_(request_id, request);
		} catch (...) {
			native_result.network_error = true;
			native_result.diagnostic = "Unexpected exception inside Android HTTP bridge";
		}

		{
			std::lock_guard<std::mutex> lock(watcher_mutex);
			finished = true;
		}
		watcher_cv.notify_all();
		if (cancel_watcher.joinable()) {
			cancel_watcher.join();
		}

		if (cancel_flag.load(std::memory_order_acquire) || cancel_forwarded) {
			native_result.cancelled = true;
			native_result.network_error = false;
			native_result.timed_out = false;
		}

		return marshal_android_http_response(native_result, request.max_response_bytes);
	}

private:
	AndroidHttpInvokeFn invoke_fn_;
	AndroidHttpCancelFn cancel_fn_;
};

#if defined(__ANDROID__)

struct JniBridgeHandle {
	std::mutex mutex;
	JavaVM *vm = nullptr;
	jclass plugin_class = nullptr;
	jclass native_result_class = nullptr;
	jmethodID execute_http_method = nullptr;
	jmethodID cancel_http_method = nullptr;
	jfieldID field_status_code = nullptr;
	jfieldID field_header_keys = nullptr;
	jfieldID field_header_values = nullptr;
	jfieldID field_body = nullptr;
	jfieldID field_network_error = nullptr;
	jfieldID field_timed_out = nullptr;
	jfieldID field_tls_error = nullptr;
	jfieldID field_cancelled = nullptr;
	jfieldID field_response_truncated = nullptr;
	jfieldID field_request_transmitted = nullptr;
	jfieldID field_diagnostic = nullptr;
};

JniBridgeHandle &jni_handle() {
	static JniBridgeHandle handle;
	return handle;
}

class ScopedJniEnv {
public:
	explicit ScopedJniEnv(JavaVM *vm) noexcept : vm_(vm) {
		if (vm_ == nullptr) {
			return;
		}
		const jint status = vm_->GetEnv(reinterpret_cast<void **>(&env_), JNI_VERSION_1_6);
		if (status == JNI_OK) {
			return;
		}
		if (status == JNI_EDETACHED) {
			if (vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK) {
				attached_ = true;
			} else {
				env_ = nullptr;
			}
		}
	}

	~ScopedJniEnv() {
		if (attached_ && vm_ != nullptr) {
			vm_->DetachCurrentThread();
		}
	}

	ScopedJniEnv(const ScopedJniEnv &) = delete;
	ScopedJniEnv &operator=(const ScopedJniEnv &) = delete;

	[[nodiscard]] JNIEnv *get() const noexcept {
		return env_;
	}

private:
	JavaVM *vm_ = nullptr;
	JNIEnv *env_ = nullptr;
	bool attached_ = false;
};

void clear_jni_exception(JNIEnv *env) noexcept {
	if (env != nullptr && env->ExceptionCheck() == JNI_TRUE) {
		env->ExceptionClear();
	}
}

std::string jstring_to_utf8(JNIEnv *env, jstring value, std::size_t max_bytes) {
	if (env == nullptr || value == nullptr) {
		return {};
	}
	const char *chars = env->GetStringUTFChars(value, nullptr);
	if (chars == nullptr) {
		clear_jni_exception(env);
		return {};
	}
	const jsize byte_len = env->GetStringUTFLength(value);
	const std::size_t safe_len =
		byte_len > 0 ? std::min(static_cast<std::size_t>(byte_len), max_bytes) : 0U;
	std::string out(chars, safe_len);
	env->ReleaseStringUTFChars(value, chars);
	return out;
}

std::vector<std::string> jstring_array_to_vector(JNIEnv *env, jobjectArray array) {
	std::vector<std::string> out;
	if (env == nullptr || array == nullptr) {
		return out;
	}
	const jsize length = env->GetArrayLength(array);
	if (length <= 0) {
		return out;
	}
	const jsize capped = std::min<jsize>(length, 256);
	out.reserve(static_cast<std::size_t>(capped));
	for (jsize index = 0; index < capped; ++index) {
		auto *elem = static_cast<jstring>(env->GetObjectArrayElement(array, index));
		clear_jni_exception(env);
		out.push_back(jstring_to_utf8(env, elem, 4096U));
		if (elem != nullptr) {
			env->DeleteLocalRef(elem);
		}
	}
	return out;
}

AndroidNativeHttpResult invoke_java_http_request(int64_t request_id,
												 const transport::HttpRequest &request) {
	AndroidNativeHttpResult result;
	JavaVM *vm = nullptr;
	jclass plugin_class = nullptr;
	jmethodID execute_method = nullptr;
	jfieldID f_status = nullptr;
	jfieldID f_keys = nullptr;
	jfieldID f_values = nullptr;
	jfieldID f_body = nullptr;
	jfieldID f_net_err = nullptr;
	jfieldID f_timed_out = nullptr;
	jfieldID f_tls_err = nullptr;
	jfieldID f_cancelled = nullptr;
	jfieldID f_truncated = nullptr;
	jfieldID f_transmitted = nullptr;
	jfieldID f_diag = nullptr;

	{
		std::lock_guard<std::mutex> lock(jni_handle().mutex);
		vm = jni_handle().vm;
		plugin_class = jni_handle().plugin_class;
		execute_method = jni_handle().execute_http_method;
		f_status = jni_handle().field_status_code;
		f_keys = jni_handle().field_header_keys;
		f_values = jni_handle().field_header_values;
		f_body = jni_handle().field_body;
		f_net_err = jni_handle().field_network_error;
		f_timed_out = jni_handle().field_timed_out;
		f_tls_err = jni_handle().field_tls_error;
		f_cancelled = jni_handle().field_cancelled;
		f_truncated = jni_handle().field_response_truncated;
		f_transmitted = jni_handle().field_request_transmitted;
		f_diag = jni_handle().field_diagnostic;
	}

	if (vm == nullptr || plugin_class == nullptr || execute_method == nullptr) {
		result.network_error = true;
		result.diagnostic = "Android JNI HTTP bridge is not registered";
		return result;
	}

	ScopedJniEnv scoped_env(vm);
	JNIEnv *env = scoped_env.get();
	if (env == nullptr) {
		result.network_error = true;
		result.diagnostic = "Failed to attach thread to Android JVM";
		return result;
	}

	if (env->PushLocalFrame(32) != JNI_OK) {
		clear_jni_exception(env);
		result.network_error = true;
		result.diagnostic = "Failed to allocate JNI local frame";
		return result;
	}

	jclass string_class = env->FindClass("java/lang/String");
	if (string_class == nullptr) {
		clear_jni_exception(env);
		env->PopLocalFrame(nullptr);
		result.network_error = true;
		result.diagnostic = "Failed to locate java/lang/String";
		return result;
	}

	jstring j_url = env->NewStringUTF(request.url.c_str());
	const jsize header_count =
		static_cast<jsize>(std::min<std::size_t>(request.headers.size(), 128U));
	jobjectArray j_keys = env->NewObjectArray(header_count, string_class, nullptr);
	jobjectArray j_values = env->NewObjectArray(header_count, string_class, nullptr);
	for (jsize index = 0; index < header_count; ++index) {
		const auto &[key, value] = request.headers[static_cast<std::size_t>(index)];
		jstring j_key = env->NewStringUTF(key.c_str());
		jstring j_value = env->NewStringUTF(value.c_str());
		env->SetObjectArrayElement(j_keys, index, j_key);
		env->SetObjectArrayElement(j_values, index, j_value);
		env->DeleteLocalRef(j_key);
		env->DeleteLocalRef(j_value);
	}

	const jsize body_len = static_cast<jsize>(std::min<std::size_t>(
		request.body.size(), static_cast<std::size_t>(std::numeric_limits<jsize>::max())));
	jbyteArray j_body = env->NewByteArray(body_len);
	if (j_body != nullptr && body_len > 0) {
		env->SetByteArrayRegion(j_body, 0, body_len,
								reinterpret_cast<const jbyte *>(request.body.data()));
	}

	const jint j_timeout = static_cast<jint>(std::min<uint32_t>(
		request.timeout_ms, static_cast<uint32_t>(std::numeric_limits<jint>::max())));
	const jint j_max_resp = static_cast<jint>(std::min<std::size_t>(
		request.max_response_bytes, static_cast<std::size_t>(std::numeric_limits<jint>::max())));

	jobject j_result =
		env->CallStaticObjectMethod(plugin_class, execute_method, static_cast<jlong>(request_id),
									j_url, j_keys, j_values, j_body, j_timeout, j_max_resp);
	if (env->ExceptionCheck() == JNI_TRUE || j_result == nullptr) {
		clear_jni_exception(env);
		env->PopLocalFrame(nullptr);
		result.network_error = true;
		result.diagnostic = "JNI call to ObserveGodotPlugin.executeHttpRequest failed";
		return result;
	}

	result.status_code = env->GetIntField(j_result, f_status);
	result.network_error = env->GetBooleanField(j_result, f_net_err) == JNI_TRUE;
	result.timed_out = env->GetBooleanField(j_result, f_timed_out) == JNI_TRUE;
	result.tls_error = env->GetBooleanField(j_result, f_tls_err) == JNI_TRUE;
	result.cancelled = env->GetBooleanField(j_result, f_cancelled) == JNI_TRUE;
	result.response_truncated = env->GetBooleanField(j_result, f_truncated) == JNI_TRUE;
	result.request_transmitted =
		(f_transmitted != nullptr) && (env->GetBooleanField(j_result, f_transmitted) == JNI_TRUE);

	auto *j_resp_keys = static_cast<jobjectArray>(env->GetObjectField(j_result, f_keys));
	auto *j_resp_vals = static_cast<jobjectArray>(env->GetObjectField(j_result, f_values));
	result.header_keys = jstring_array_to_vector(env, j_resp_keys);
	result.header_values = jstring_array_to_vector(env, j_resp_vals);

	auto *j_resp_body = static_cast<jbyteArray>(env->GetObjectField(j_result, f_body));
	if (j_resp_body != nullptr) {
		const jsize resp_len = env->GetArrayLength(j_resp_body);
		if (resp_len > 0) {
			const std::size_t capped_len = std::min<std::size_t>(static_cast<std::size_t>(resp_len),
																 request.max_response_bytes);
			result.body.resize(capped_len);
			env->GetByteArrayRegion(j_resp_body, 0, static_cast<jsize>(capped_len),
									reinterpret_cast<jbyte *>(result.body.data()));
			if (static_cast<std::size_t>(resp_len) > capped_len) {
				result.response_truncated = true;
			}
		}
	}

	auto *j_diag = static_cast<jstring>(env->GetObjectField(j_result, f_diag));
	result.diagnostic = jstring_to_utf8(env, j_diag, 2048U);

	clear_jni_exception(env);
	env->PopLocalFrame(nullptr);
	return result;
}

void cancel_java_http_request(int64_t request_id) {
	JavaVM *vm = nullptr;
	jclass plugin_class = nullptr;
	jmethodID cancel_method = nullptr;
	{
		std::lock_guard<std::mutex> lock(jni_handle().mutex);
		vm = jni_handle().vm;
		plugin_class = jni_handle().plugin_class;
		cancel_method = jni_handle().cancel_http_method;
	}
	if (vm == nullptr || plugin_class == nullptr || cancel_method == nullptr) {
		return;
	}
	ScopedJniEnv scoped_env(vm);
	JNIEnv *env = scoped_env.get();
	if (env == nullptr) {
		return;
	}
	env->CallStaticVoidMethod(plugin_class, cancel_method, static_cast<jlong>(request_id));
	clear_jni_exception(env);
}

#endif // defined(__ANDROID__)

} // namespace

void set_android_bridge_callbacks(AndroidBridgeCallbacks callbacks) {
	std::lock_guard<std::mutex> lock(bridge_state().mutex);
	bridge_state().callbacks = std::move(callbacks);
}

void set_android_bridge_state_observer(AndroidBridgeStateObserver observer) {
	std::lock_guard<std::mutex> lock(bridge_state().mutex);
	bridge_state().state_observer = std::move(observer);
}

AndroidBridgeSnapshot get_android_bridge_snapshot() {
	std::lock_guard<std::mutex> lock(bridge_state().mutex);
	return bridge_state().snapshot;
}

void update_android_bridge_registration(bool registered) {
	AndroidBridgeSnapshot snapshot_copy;
	AndroidBridgeStateObserver observer_copy;
	{
		std::lock_guard<std::mutex> lock(bridge_state().mutex);
		bridge_state().snapshot.bridge_registered = registered;
		if (!registered) {
			bridge_state().snapshot.anr_watchdog_active = false;
		}
		snapshot_copy = bridge_state().snapshot;
		observer_copy = bridge_state().state_observer;
	}
	if (observer_copy) {
		try {
			observer_copy(snapshot_copy);
		} catch (...) {
		}
	}
}

void notify_android_bridge_registration_for_tests(bool registered) {
	update_android_bridge_registration(registered);
}

void reset_android_bridge_state_for_tests() {
	std::lock_guard<std::mutex> lock(bridge_state().mutex);
	bridge_state().snapshot = AndroidBridgeSnapshot{};
	bridge_state().callbacks = AndroidBridgeCallbacks{};
	bridge_state().state_observer = {};
}

AndroidLifecycleState decode_android_lifecycle_state(int32_t raw_state) noexcept {
	switch (raw_state) {
	case 0:
		return AndroidLifecycleState::Created;
	case 1:
		return AndroidLifecycleState::MainLoopStarted;
	case 2:
		return AndroidLifecycleState::Resumed;
	case 3:
		return AndroidLifecycleState::Paused;
	case 4:
		return AndroidLifecycleState::Stopped;
	case 5:
		return AndroidLifecycleState::Destroyed;
	case 6:
		return AndroidLifecycleState::Terminating;
	default:
		return AndroidLifecycleState::Created;
	}
}

void notify_android_lifecycle_state(int32_t raw_state) {
	const AndroidLifecycleState state = decode_android_lifecycle_state(raw_state);
	std::function<void(AndroidLifecycleState)> callback;
	AndroidBridgeSnapshot snapshot_copy;
	AndroidBridgeStateObserver observer_copy;
	{
		std::lock_guard<std::mutex> lock(bridge_state().mutex);
		bridge_state().snapshot.lifecycle_state = state;
		callback = bridge_state().callbacks.on_lifecycle_changed;
		snapshot_copy = bridge_state().snapshot;
		observer_copy = bridge_state().state_observer;
	}
	if (callback) {
		try {
			callback(state);
		} catch (...) {
			// Never allow callback exceptions to escape JNI or platform hooks.
		}
	}
	if (observer_copy) {
		try {
			observer_copy(snapshot_copy);
		} catch (...) {
		}
	}
}

void notify_android_anr_watchdog_state(bool active) {
	AndroidBridgeSnapshot snapshot_copy;
	AndroidBridgeStateObserver observer_copy;
	{
		std::lock_guard<std::mutex> lock(bridge_state().mutex);
		bridge_state().snapshot.anr_watchdog_active =
			active && bridge_state().snapshot.bridge_registered;
		snapshot_copy = bridge_state().snapshot;
		observer_copy = bridge_state().state_observer;
	}
	if (observer_copy) {
		try {
			observer_copy(snapshot_copy);
		} catch (...) {
		}
	}
}

void notify_android_metadata_json(std::string metadata_json) {
	if (metadata_json.size() > kMaxMetadataJsonBytes) {
		metadata_json.resize(kMaxMetadataJsonBytes);
	}
	std::function<void(const std::string &)> callback;
	{
		std::lock_guard<std::mutex> lock(bridge_state().mutex);
		bridge_state().snapshot.metadata_json = metadata_json;
		callback = bridge_state().callbacks.on_metadata_updated;
	}
	if (callback) {
		try {
			callback(metadata_json);
		} catch (...) {
			// Keep platform callback boundary exception-free.
		}
	}
}

void notify_android_recovery_directory(std::string directory) {
	if (directory.size() > kMaxPathBytes) {
		directory.resize(kMaxPathBytes);
	}
	std::function<void(const std::string &)> callback;
	{
		std::lock_guard<std::mutex> lock(bridge_state().mutex);
		bridge_state().snapshot.recovery_directory = directory;
		callback = bridge_state().callbacks.on_recovery_directory_ready;
	}
	if (callback) {
		try {
			callback(directory);
		} catch (...) {
			// Keep platform callback boundary exception-free.
		}
	}
}

void notify_android_recovery_artifact(std::string artifact_path) {
	if (artifact_path.empty()) {
		return;
	}
	if (artifact_path.size() > kMaxPathBytes) {
		artifact_path.resize(kMaxPathBytes);
	}
	std::function<void(const std::string &)> callback;
	{
		std::lock_guard<std::mutex> lock(bridge_state().mutex);
		auto &artifacts = bridge_state().snapshot.discovered_artifacts;
		if (std::find(artifacts.begin(), artifacts.end(), artifact_path) == artifacts.end()) {
			if (artifacts.size() >= kMaxCachedDiscoveredArtifacts) {
				artifacts.erase(artifacts.begin());
			}
			artifacts.push_back(artifact_path);
		}
		callback = bridge_state().callbacks.on_recovery_artifact_discovered;
	}
	if (callback) {
		try {
			callback(artifact_path);
		} catch (...) {
			// Keep platform callback boundary exception-free.
		}
	}
}

std::string redact_android_http_diagnostic(std::string_view diagnostic) {
	std::string out(diagnostic);
	std::size_t cursor = 0U;
	while (cursor < out.size()) {
		const std::size_t eq_pos = out.find('=', cursor);
		if (eq_pos == std::string::npos) {
			break;
		}
		// Inspect the token immediately preceding '=' for a key suffix.
		std::size_t token_start = eq_pos;
		while (token_start > 0U) {
			const unsigned char ch = static_cast<unsigned char>(out[token_start - 1U]);
			if (std::isalnum(ch) || ch == '_' || ch == '-') {
				--token_start;
			} else {
				break;
			}
		}
		const std::string_view key_name(out.data() + token_start, eq_pos - token_start);
		const bool is_secret_key = (key_name.size() >= 3U &&
									ascii_iequals(key_name.substr(key_name.size() - 3U), "key")) ||
								   ascii_iequals(key_name, "token") ||
								   ascii_iequals(key_name, "secret");
		if (!is_secret_key) {
			cursor = eq_pos + 1U;
			continue;
		}
		std::size_t value_start = eq_pos + 1U;
		while (value_start < out.size() &&
			   std::isspace(static_cast<unsigned char>(out[value_start]))) {
			++value_start;
		}
		std::size_t value_end = value_start;
		while (value_end < out.size() && out[value_end] != ',' && out[value_end] != ';' &&
			   !std::isspace(static_cast<unsigned char>(out[value_end]))) {
			++value_end;
		}
		constexpr std::string_view kRedacted = "[REDACTED]";
		out.replace(value_start, value_end - value_start, kRedacted);
		cursor = value_start + kRedacted.size();
	}
	return out;
}

transport::HttpResponse marshal_android_http_response(const AndroidNativeHttpResult &native_result,
													  std::size_t max_response_bytes) {
	transport::HttpResponse response;
	response.status_code = native_result.status_code;
	response.network_error = native_result.network_error;
	response.timed_out = native_result.timed_out;
	response.tls_error = native_result.tls_error;
	response.cancelled = native_result.cancelled;
	response.response_truncated = native_result.response_truncated;
	response.request_transmitted =
		native_result.request_transmitted || (native_result.status_code > 0);
	response.diagnostic = redact_android_http_diagnostic(native_result.diagnostic);

	const std::size_t header_count =
		std::min(native_result.header_keys.size(), native_result.header_values.size());
	response.headers.reserve(header_count);
	for (std::size_t index = 0; index < header_count; ++index) {
		if (!native_result.header_keys[index].empty()) {
			response.headers.emplace_back(native_result.header_keys[index],
										  native_result.header_values[index]);
		}
	}

	const std::size_t effective_cap =
		max_response_bytes == 0U ? core::kDefaultMaxErrorResponseBytes : max_response_bytes;
	if (native_result.body.size() > effective_cap) {
		response.body.assign(native_result.body.begin(),
							 native_result.body.begin() +
								 static_cast<std::ptrdiff_t>(effective_cap));
		response.response_truncated = true;
	} else {
		response.body = native_result.body;
	}

	return response;
}

std::shared_ptr<transport::HttpTransportAdapter>
create_android_http_adapter(AndroidHttpInvokeFn invoke_fn, AndroidHttpCancelFn cancel_fn) {
	return std::make_shared<DelegatingAndroidHttpAdapter>(std::move(invoke_fn),
														  std::move(cancel_fn));
}

} // namespace observe::platform

#if defined(__ANDROID__)

extern "C" {

JNIEXPORT void JNICALL Java_games_cafecito_observe_ObserveGodotPlugin_nativeRegisterBridge(
	JNIEnv *env, jclass plugin_class) {
	if (env == nullptr || plugin_class == nullptr) {
		return;
	}
	JavaVM *vm = nullptr;
	if (env->GetJavaVM(&vm) != JNI_OK || vm == nullptr) {
		return;
	}

	jclass local_result_class =
		env->FindClass("games/cafecito/observe/ObserveAndroidHttpAdapter$NativeHttpResult");
	if (local_result_class == nullptr) {
		observe::platform::clear_jni_exception(env);
		return;
	}

	jmethodID execute_method = env->GetStaticMethodID(
		plugin_class, "executeHttpRequest",
		"(JLjava/lang/String;[Ljava/lang/String;[Ljava/lang/String;[BII)"
		"Lgames/cafecito/observe/ObserveAndroidHttpAdapter$NativeHttpResult;");
	jmethodID cancel_method = env->GetStaticMethodID(plugin_class, "cancelHttpRequest", "(J)V");

	jfieldID f_status = env->GetFieldID(local_result_class, "statusCode", "I");
	jfieldID f_keys = env->GetFieldID(local_result_class, "headerKeys", "[Ljava/lang/String;");
	jfieldID f_values = env->GetFieldID(local_result_class, "headerValues", "[Ljava/lang/String;");
	jfieldID f_body = env->GetFieldID(local_result_class, "body", "[B");
	jfieldID f_net_err = env->GetFieldID(local_result_class, "networkError", "Z");
	jfieldID f_timed_out = env->GetFieldID(local_result_class, "timedOut", "Z");
	jfieldID f_tls_err = env->GetFieldID(local_result_class, "tlsError", "Z");
	jfieldID f_cancelled = env->GetFieldID(local_result_class, "cancelled", "Z");
	jfieldID f_truncated = env->GetFieldID(local_result_class, "responseTruncated", "Z");
	jfieldID f_transmitted = env->GetFieldID(local_result_class, "requestTransmitted", "Z");
	jfieldID f_diag = env->GetFieldID(local_result_class, "diagnostic", "Ljava/lang/String;");

	if (env->ExceptionCheck() == JNI_TRUE || execute_method == nullptr ||
		cancel_method == nullptr || f_status == nullptr || f_keys == nullptr ||
		f_values == nullptr || f_body == nullptr || f_net_err == nullptr ||
		f_timed_out == nullptr || f_tls_err == nullptr || f_cancelled == nullptr ||
		f_truncated == nullptr || f_transmitted == nullptr || f_diag == nullptr) {
		observe::platform::clear_jni_exception(env);
		env->DeleteLocalRef(local_result_class);
		return;
	}

	auto *global_plugin = static_cast<jclass>(env->NewGlobalRef(plugin_class));
	auto *global_result = static_cast<jclass>(env->NewGlobalRef(local_result_class));
	env->DeleteLocalRef(local_result_class);
	if (global_plugin == nullptr || global_result == nullptr) {
		if (global_plugin != nullptr) {
			env->DeleteGlobalRef(global_plugin);
		}
		if (global_result != nullptr) {
			env->DeleteGlobalRef(global_result);
		}
		observe::platform::clear_jni_exception(env);
		return;
	}

	{
		std::lock_guard<std::mutex> lock(observe::platform::jni_handle().mutex);
		if (observe::platform::jni_handle().plugin_class != nullptr) {
			env->DeleteGlobalRef(observe::platform::jni_handle().plugin_class);
		}
		if (observe::platform::jni_handle().native_result_class != nullptr) {
			env->DeleteGlobalRef(observe::platform::jni_handle().native_result_class);
		}
		observe::platform::jni_handle().vm = vm;
		observe::platform::jni_handle().plugin_class = global_plugin;
		observe::platform::jni_handle().native_result_class = global_result;
		observe::platform::jni_handle().execute_http_method = execute_method;
		observe::platform::jni_handle().cancel_http_method = cancel_method;
		observe::platform::jni_handle().field_status_code = f_status;
		observe::platform::jni_handle().field_header_keys = f_keys;
		observe::platform::jni_handle().field_header_values = f_values;
		observe::platform::jni_handle().field_body = f_body;
		observe::platform::jni_handle().field_network_error = f_net_err;
		observe::platform::jni_handle().field_timed_out = f_timed_out;
		observe::platform::jni_handle().field_tls_error = f_tls_err;
		observe::platform::jni_handle().field_cancelled = f_cancelled;
		observe::platform::jni_handle().field_response_truncated = f_truncated;
		observe::platform::jni_handle().field_request_transmitted = f_transmitted;
		observe::platform::jni_handle().field_diagnostic = f_diag;
	}

	observe::transport::set_platform_http_adapter(observe::platform::create_android_http_adapter(
		&observe::platform::invoke_java_http_request,
		&observe::platform::cancel_java_http_request));

	observe::platform::update_android_bridge_registration(true);
}

JNIEXPORT void JNICALL Java_games_cafecito_observe_ObserveGodotPlugin_nativeUnregisterBridge(
	JNIEnv *env, jclass /*plugin_class*/) {
	observe::transport::set_platform_http_adapter(nullptr);
	{
		std::lock_guard<std::mutex> lock(observe::platform::jni_handle().mutex);
		if (env != nullptr) {
			if (observe::platform::jni_handle().plugin_class != nullptr) {
				env->DeleteGlobalRef(observe::platform::jni_handle().plugin_class);
			}
			if (observe::platform::jni_handle().native_result_class != nullptr) {
				env->DeleteGlobalRef(observe::platform::jni_handle().native_result_class);
			}
		}
		observe::platform::jni_handle().vm = nullptr;
		observe::platform::jni_handle().plugin_class = nullptr;
		observe::platform::jni_handle().native_result_class = nullptr;
		observe::platform::jni_handle().execute_http_method = nullptr;
		observe::platform::jni_handle().cancel_http_method = nullptr;
	}
	observe::platform::update_android_bridge_registration(false);
}

JNIEXPORT void JNICALL Java_games_cafecito_observe_ObserveGodotPlugin_nativeOnLifecycleStateChanged(
	JNIEnv * /*env*/, jclass /*plugin_class*/, jint lifecycle_state) {
	observe::platform::notify_android_lifecycle_state(static_cast<int32_t>(lifecycle_state));
}

JNIEXPORT void JNICALL
Java_games_cafecito_observe_ObserveGodotPlugin_nativeOnAnrWatchdogStateChanged(
	JNIEnv * /*env*/, jclass /*plugin_class*/, jboolean active) {
	observe::platform::notify_android_anr_watchdog_state(active == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_games_cafecito_observe_ObserveGodotPlugin_nativeOnMetadataUpdated(
	JNIEnv *env, jclass /*plugin_class*/, jstring metadata_json) {
	observe::platform::notify_android_metadata_json(observe::platform::jstring_to_utf8(
		env, metadata_json, observe::platform::kMaxMetadataJsonBytes));
}

JNIEXPORT void JNICALL
Java_games_cafecito_observe_ObserveGodotPlugin_nativeOnRecoveryDirectoryReady(
	JNIEnv *env, jclass /*plugin_class*/, jstring recovery_directory) {
	observe::platform::notify_android_recovery_directory(observe::platform::jstring_to_utf8(
		env, recovery_directory, observe::platform::kMaxPathBytes));
}

JNIEXPORT void JNICALL
Java_games_cafecito_observe_ObserveGodotPlugin_nativeOnRecoveryArtifactDiscovered(
	JNIEnv *env, jclass /*plugin_class*/, jstring artifact_path) {
	observe::platform::notify_android_recovery_artifact(
		observe::platform::jstring_to_utf8(env, artifact_path, observe::platform::kMaxPathBytes));
}

} // extern "C"

#endif // defined(__ANDROID__)
