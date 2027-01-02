// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#if (defined(__APPLE__) && defined(__MACH__))

#include "config/config.h"
#include "utils/downloader.h"
#include "utils/int_to_string.h"
#import <Foundation/Foundation.h>
#include <cstdint>
#include <dispatch/dispatch.h>
#include <utility>

namespace DNCDbg
{

namespace
{

constexpr NSInteger httpStatusOk = 200;
constexpr NSInteger httpStatusMultipleChoices = 300;

// NSURLSession has no value that disables the timeout: a zero timeout interval makes the session
// fall back to its defaults (60 seconds per request). The libcurl and WinHTTP implementations treat
// a zero configured timeout as unlimited, so zero is expressed with an interval far beyond any
// request.
constexpr NSTimeInterval unlimitedTimeoutIntervalSeconds = 100.0 * 365.0 * 24.0 * 60.0 * 60.0;

std::string NSStringToString(NSString *pValue)
{
    const char *pUtf8Value = pValue.UTF8String;
    return pUtf8Value == nullptr ? std::string() : std::string(pUtf8Value);
}

} // unnamed namespace

bool DownloadSource(const std::string &urlStr, std::string &output)
{
    // Every return path assigns `output`, so clearing it up front is unnecessary.
    // Skipping the clear also keeps the function correct if `urlStr` and `output`
    // refer to the same object; clearing `output` would otherwise empty the URL.
    if (urlStr.empty())
    {
        output = "URL must not be empty";
        return false;
    }

    @autoreleasepool
    {
        NSString *const pUrlString = [NSString stringWithUTF8String:urlStr.c_str()];
        if (pUrlString == nil)
        {
            output = "URL is not valid UTF-8";
            return false;
        }

        NSURL *const pUrl = [NSURL URLWithString:pUrlString];
        if (pUrl == nil)
        {
            output = "URL must be an absolute HTTP or HTTPS URL";
            return false;
        }

        NSString *const pScheme = pUrl.scheme.lowercaseString;
        if (pUrl.host == nil || (![pScheme isEqualToString:@"http"] && ![pScheme isEqualToString:@"https"]))
        {
            output = "URL must be an absolute HTTP or HTTPS URL";
            return false;
        }

        const uint32_t requestTimeoutMs = Config::GetHttpRequestTimeoutMs();
        // A zero timeout disables the limit, as in the libcurl and WinHTTP implementations (see
        // unlimitedTimeoutIntervalSeconds).
        const NSTimeInterval requestTimeoutSeconds = requestTimeoutMs == 0
                                                         ? unlimitedTimeoutIntervalSeconds
                                                         : static_cast<NSTimeInterval>(requestTimeoutMs) / 1000.0;
        NSURLSessionConfiguration *const pConfiguration = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        pConfiguration.timeoutIntervalForRequest = requestTimeoutSeconds;
        pConfiguration.timeoutIntervalForResource = requestTimeoutSeconds;

        // dispatch_semaphore_create() fails only when the system is out of memory.
        dispatch_semaphore_t const pSemaphore = dispatch_semaphore_create(0);
        if (pSemaphore == nullptr)
        {
            output = "Failed to create the completion semaphore";
            return false;
        }

        NSURLSession *const pSession = [NSURLSession sessionWithConfiguration:pConfiguration];
        __block bool succeeded = false;
        __block std::string downloadedData;
        __block std::string errorMessage;

        NSURLSessionDataTask *const pTask =
            [pSession dataTaskWithURL:pUrl
                    completionHandler:^(NSData *pData, NSURLResponse *pResponse, NSError *pError) {
                      if (pError != nil)
                      {
                          errorMessage = "Request error: " + NSStringToString(pError.localizedDescription);
                      }
                      else if (![pResponse isKindOfClass:[NSHTTPURLResponse class]])
                      {
                          errorMessage = "Response is not an HTTP response";
                      }
                      else
                      {
                          const NSInteger statusCode = [static_cast<NSHTTPURLResponse *>(pResponse) statusCode];
                          if (statusCode < httpStatusOk || statusCode >= httpStatusMultipleChoices)
                          {
                              errorMessage = "HTTP request failed with status code " + IntegerToString(statusCode);
                          }
                          else
                          {
                              const NSUInteger length = pData.length;
                              if (length != 0)
                              {
                                  downloadedData.assign(static_cast<const char *>(pData.bytes), length);
                              }
                              succeeded = true;
                          }
                      }

                      dispatch_semaphore_signal(pSemaphore);
                    }];

        [pTask resume];
        // DownloadSource is intentionally synchronous because the downloaded data is returned to the caller.
        // NOLINTNEXTLINE(clang-analyzer-optin.performance.GCDAntipattern)
        dispatch_semaphore_wait(pSemaphore, DISPATCH_TIME_FOREVER);
        [pSession invalidateAndCancel];
        // Without ARC, dispatch_semaphore_create() returns a +1 reference that must be balanced.
        dispatch_release(pSemaphore);

        if (succeeded)
        {
            output = std::move(downloadedData);
            return true;
        }

        if (errorMessage.empty())
        {
            output = "Request failed";
        }
        else
        {
            output = std::move(errorMessage);
        }
        return false;
    }
}

} // namespace DNCDbg

#endif // (defined(__APPLE__) && defined(__MACH__))
