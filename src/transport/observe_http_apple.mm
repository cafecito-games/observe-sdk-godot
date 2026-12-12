// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "transport/observe_http.h"

#if defined(__APPLE__)

#import <Foundation/Foundation.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace {

struct AppleTaskState {
	std::mutex mutex;
	std::condition_variable cv;
	observe::transport::HttpResponse response;
	std::size_t max_response_bytes = 0U;
	bool completed = false;
	bool truncated = false;
	bool cancelled_by_caller = false;
	bool timed_out_by_deadline = false;
};

[[nodiscard]] bool is_apple_tls_error(NSInteger code) noexcept {
	switch (code) {
	case NSURLErrorSecureConnectionFailed:
	case NSURLErrorServerCertificateHasBadDate:
	case NSURLErrorServerCertificateUntrusted:
	case NSURLErrorServerCertificateHasUnknownRoot:
	case NSURLErrorServerCertificateNotYetValid:
	case NSURLErrorClientCertificateRejected:
	case NSURLErrorClientCertificateRequired:
	case NSURLErrorAppTransportSecurityRequiresSecureConnection:
		return true;
	default:
		return false;
	}
}

} // namespace

@interface ObserveAppleSessionDelegate
	: NSObject <NSURLSessionDataDelegate, NSURLSessionTaskDelegate> {
	std::mutex tasks_mutex_;
	std::unordered_map<NSUInteger, std::shared_ptr<AppleTaskState>> tasks_;
}

- (void)registerState:(std::shared_ptr<AppleTaskState>)state forTaskId:(NSUInteger)taskId;
- (std::shared_ptr<AppleTaskState>)lookupState:(NSUInteger)taskId;
- (std::shared_ptr<AppleTaskState>)takeState:(NSUInteger)taskId;

@end

@implementation ObserveAppleSessionDelegate

- (void)registerState:(std::shared_ptr<AppleTaskState>)state forTaskId:(NSUInteger)taskId {
	std::lock_guard<std::mutex> lock(tasks_mutex_);
	tasks_[taskId] = std::move(state);
}

- (std::shared_ptr<AppleTaskState>)lookupState:(NSUInteger)taskId {
	std::lock_guard<std::mutex> lock(tasks_mutex_);
	const auto it = tasks_.find(taskId);
	if (it == tasks_.end()) {
		return nullptr;
	}
	return it->second;
}

- (std::shared_ptr<AppleTaskState>)takeState:(NSUInteger)taskId {
	std::lock_guard<std::mutex> lock(tasks_mutex_);
	const auto it = tasks_.find(taskId);
	if (it == tasks_.end()) {
		return nullptr;
	}
	std::shared_ptr<AppleTaskState> state = std::move(it->second);
	tasks_.erase(it);
	return state;
}

- (void)URLSession:(NSURLSession *)session
						  task:(NSURLSessionTask *)task
	willPerformHTTPRedirection:(NSHTTPURLResponse *)response
					newRequest:(NSURLRequest *)request
			 completionHandler:(void (^)(NSURLRequest *_Nullable))completionHandler {
	(void)session;
	(void)task;
	(void)response;
	(void)request;
	// Strictly refuse all redirects so project credentials are never forwarded.
	completionHandler(nil);
}

- (void)URLSession:(NSURLSession *)session
			  dataTask:(NSURLSessionDataTask *)dataTask
	didReceiveResponse:(NSURLResponse *)response
	 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
	(void)session;
	std::shared_ptr<AppleTaskState> state = [self lookupState:dataTask.taskIdentifier];
	if (state != nullptr && [response isKindOfClass:[NSHTTPURLResponse class]]) {
		auto *http_response = static_cast<NSHTTPURLResponse *>(response);
		std::lock_guard<std::mutex> lock(state->mutex);
		state->response.status_code = static_cast<int>(http_response.statusCode);
		state->response.headers.clear();
		NSDictionary *header_fields = http_response.allHeaderFields;
		for (id key in header_fields) {
			id val = header_fields[key];
			if ([key isKindOfClass:[NSString class]] && [val isKindOfClass:[NSString class]]) {
				const char *name_utf8 = [static_cast<NSString *>(key) UTF8String];
				const char *val_utf8 = [static_cast<NSString *>(val) UTF8String];
				if (name_utf8 != nullptr && val_utf8 != nullptr) {
					state->response.headers.emplace_back(name_utf8, val_utf8);
				}
			}
		}
	}
	completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession *)session
		  dataTask:(NSURLSessionDataTask *)dataTask
	didReceiveData:(NSData *)data {
	(void)session;
	std::shared_ptr<AppleTaskState> state = [self lookupState:dataTask.taskIdentifier];
	if (state == nullptr || data == nil) {
		return;
	}

	bool should_cancel = false;
	{
		std::lock_guard<std::mutex> lock(state->mutex);
		if (state->completed || state->truncated) {
			return;
		}
		const std::size_t chunk_length = static_cast<std::size_t>(data.length);
		const std::size_t cap = state->max_response_bytes;
		const auto *raw = static_cast<const uint8_t *>(data.bytes);
		if (state->response.body.size() + chunk_length > cap) {
			const std::size_t remaining =
				cap > state->response.body.size() ? cap - state->response.body.size() : 0U;
			if (remaining > 0U && raw != nullptr) {
				state->response.body.insert(state->response.body.end(), raw, raw + remaining);
			}
			state->truncated = true;
			state->response.response_truncated = true;
			should_cancel = true;
		} else if (chunk_length > 0U && raw != nullptr) {
			state->response.body.insert(state->response.body.end(), raw, raw + chunk_length);
		}
	}

	if (should_cancel) {
		[dataTask cancel];
	}
}

- (void)URLSession:(NSURLSession *)session
					task:(NSURLSessionTask *)task
	didCompleteWithError:(NSError *_Nullable)error {
	(void)session;
	std::shared_ptr<AppleTaskState> state = [self takeState:task.taskIdentifier];
	if (state == nullptr) {
		return;
	}

	std::lock_guard<std::mutex> lock(state->mutex);
	state->response.request_transmitted =
		(state->response.status_code > 0) || (task.countOfBytesSent > 0);
	if (state->truncated) {
		state->response.response_truncated = true;
	} else if (state->cancelled_by_caller) {
		state->response.cancelled = true;
		state->response.diagnostic = "http request cancelled";
	} else if (state->timed_out_by_deadline) {
		state->response.timed_out = true;
		state->response.diagnostic = "http request timed out";
	} else if (error != nil) {
		if ([error.domain isEqualToString:NSURLErrorDomain]) {
			if (is_apple_tls_error(error.code)) {
				state->response.tls_error = true;
				state->response.diagnostic =
					"tls validation failed (code " + std::to_string(error.code) + ")";
			} else if (error.code == NSURLErrorTimedOut) {
				state->response.timed_out = true;
				state->response.diagnostic = "http request timed out";
			} else if (error.code == NSURLErrorCancelled) {
				state->response.cancelled = true;
				state->response.diagnostic = "http request cancelled";
			} else {
				state->response.network_error = true;
				state->response.diagnostic =
					"network transport error (code " + std::to_string(error.code) + ")";
			}
		} else {
			state->response.network_error = true;
			state->response.diagnostic =
				"network transport error (code " + std::to_string(error.code) + ")";
		}
	}

	state->completed = true;
	state->cv.notify_all();
}

@end

namespace observe::transport {
namespace {

class AppleHttpTransportAdapter final : public HttpTransportAdapter {
public:
	AppleHttpTransportAdapter() {
		@autoreleasepool {
			NSURLSessionConfiguration *config =
				[NSURLSessionConfiguration ephemeralSessionConfiguration];
			config.URLCache = nil;
			config.HTTPCookieStorage = nil;
			config.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
			config.HTTPShouldSetCookies = NO;
			config.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;

			delegate_ = [[ObserveAppleSessionDelegate alloc] init];
			delegate_queue_ = [[NSOperationQueue alloc] init];
			delegate_queue_.name = @"games.cafecito.observe.http";
			delegate_queue_.maxConcurrentOperationCount = 4;

			session_ = [NSURLSession sessionWithConfiguration:config
													 delegate:delegate_
												delegateQueue:delegate_queue_];
		}
	}

	~AppleHttpTransportAdapter() override {
		@autoreleasepool {
			if (session_ != nil) {
				[session_ invalidateAndCancel];
				session_ = nil;
			}
			delegate_ = nil;
			delegate_queue_ = nil;
		}
	}

	AppleHttpTransportAdapter(const AppleHttpTransportAdapter &) = delete;
	AppleHttpTransportAdapter &operator=(const AppleHttpTransportAdapter &) = delete;

	HttpResponse send(const HttpRequest &request, const std::atomic<bool> &cancel_flag) override {
		HttpResponse response;
		if (cancel_flag.load(std::memory_order_acquire)) {
			response.cancelled = true;
			response.diagnostic = "http request cancelled";
			return response;
		}

		@autoreleasepool {
			NSString *url_string = [NSString stringWithUTF8String:request.url.c_str()];
			NSURL *ns_url = url_string != nil ? [NSURL URLWithString:url_string] : nil;
			if (ns_url == nil) {
				response.network_error = true;
				response.diagnostic = "invalid request url";
				return response;
			}

			const double timeout_seconds =
				request.timeout_ms > 0U ? static_cast<double>(request.timeout_ms) / 1000.0 : 0.001;
			NSMutableURLRequest *url_request =
				[NSMutableURLRequest requestWithURL:ns_url
										cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
									timeoutInterval:timeout_seconds];
			url_request.HTTPMethod = @"POST";
			if (!request.body.empty()) {
				url_request.HTTPBody = [NSData dataWithBytes:request.body.data()
													  length:request.body.size()];
			}
			for (const auto &[header_name, header_value] : request.headers) {
				NSString *ns_name = [NSString stringWithUTF8String:header_name.c_str()];
				NSString *ns_value = [NSString stringWithUTF8String:header_value.c_str()];
				if (ns_name != nil && ns_value != nil) {
					[url_request setValue:ns_value forHTTPHeaderField:ns_name];
				}
			}

			auto state = std::make_shared<AppleTaskState>();
			state->max_response_bytes = request.max_response_bytes;

			NSURLSessionDataTask *task = [session_ dataTaskWithRequest:url_request];
			[delegate_ registerState:state forTaskId:task.taskIdentifier];
			[task resume];

			const auto timeout_duration =
				std::chrono::milliseconds(request.timeout_ms > 0U ? request.timeout_ms : 1U);
			const auto deadline = std::chrono::steady_clock::now() + timeout_duration;

			std::unique_lock<std::mutex> lock(state->mutex);
			while (!state->completed) {
				if (cancel_flag.load(std::memory_order_acquire)) {
					state->cancelled_by_caller = true;
					lock.unlock();
					[task cancel];
					lock.lock();
					state->cv.wait_for(lock, std::chrono::milliseconds(250),
									   [&]() { return state->completed; });
					if (!state->completed) {
						state->response.cancelled = true;
						state->response.diagnostic = "http request cancelled";
					}
					break;
				}
				const auto now = std::chrono::steady_clock::now();
				if (now >= deadline) {
					state->timed_out_by_deadline = true;
					lock.unlock();
					[task cancel];
					lock.lock();
					state->cv.wait_for(lock, std::chrono::milliseconds(250),
									   [&]() { return state->completed; });
					if (!state->completed) {
						state->response.timed_out = true;
						state->response.diagnostic = "http request timed out";
					}
					break;
				}
				const auto remaining = deadline - now;
				const auto poll_slice =
					std::chrono::duration_cast<std::chrono::steady_clock::duration>(
						std::chrono::milliseconds(5));
				state->cv.wait_for(lock, std::min(remaining, poll_slice),
								   [&]() { return state->completed; });
			}
			response = state->response;
		}
		return response;
	}

private:
	NSURLSession *session_ = nil;
	ObserveAppleSessionDelegate *delegate_ = nil;
	NSOperationQueue *delegate_queue_ = nil;
};

} // namespace

std::shared_ptr<HttpTransportAdapter> create_apple_http_adapter() {
	return std::make_shared<AppleHttpTransportAdapter>();
}

} // namespace observe::transport

#endif // defined(__APPLE__)
