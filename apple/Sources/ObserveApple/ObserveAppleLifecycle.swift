// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

import Foundation
import os

#if canImport(AppKit) && os(macOS)
import AppKit
#elseif canImport(UIKit) && os(iOS)
import UIKit
#endif

/// Application lifecycle transition emitted by macOS `NSApplication` or iOS `UIApplication`.
public enum ObserveAppleLifecycleEvent: String, Codable, Sendable, Equatable {
    case didBecomeActive = "did_become_active"
    case willResignActive = "will_resign_active"
    case didEnterBackground = "did_enter_background"
    case willEnterForeground = "will_enter_foreground"
    case willTerminate = "will_terminate"
}

/// Coarse application foreground/background state tracked by ``ObserveAppleLifecycleMonitor``.
public enum ObserveAppleLifecycleState: String, Codable, Sendable, Equatable {
    case active
    case inactive
    case background
    case terminated
}

/// Opaque identifier returned when registering an Apple lifecycle observer.
public struct ObserveAppleLifecycleObserverToken: Hashable, Sendable {
    fileprivate let rawValue: UInt64
}

/// Thread-safe observer bridge for macOS `NSApplication` and iOS `UIApplication`
/// foreground, background, and termination notifications.
///
/// Observers receive immutable ``ObserveAppleLifecycleEvent`` values without invoking
/// Godot objects or performing network I/O.
public final class ObserveAppleLifecycleMonitor: Sendable {
    private struct NotificationTokenBox: @unchecked Sendable {
        let token: NSObjectProtocol
    }

    private struct State: Sendable {
        var isStarted = false
        var currentState: ObserveAppleLifecycleState = .active
        var nextTokenValue: UInt64 = 1
        var observers: [UInt64: @Sendable (ObserveAppleLifecycleEvent) -> Void] = [:]
        var notificationTokens: [NotificationTokenBox] = []
    }

    private let notificationCenter: NotificationCenter
    private let lockedState = OSAllocatedUnfairLock(initialState: State())

    /// Shared lifecycle monitor bound to `NotificationCenter.default`.
    public static let shared = ObserveAppleLifecycleMonitor()

    /// Creates a lifecycle monitor observing notifications on `notificationCenter`.
    public init(notificationCenter: NotificationCenter = .default) {
        self.notificationCenter = notificationCenter
    }

    deinit {
        stop()
    }

    /// Current coarse lifecycle state observed by this monitor.
    public var currentState: ObserveAppleLifecycleState {
        lockedState.withLock { $0.currentState }
    }

    /// Whether notification center hooks are currently active.
    public var isStarted: Bool {
        lockedState.withLock { $0.isStarted }
    }

    /// Starts observing Apple platform foreground/background/termination notifications.
    ///
    /// Thread affinity: safe to call from any thread; idempotent.
    /// Failure behavior: never fails.
    public func start() {
        let alreadyStarted = lockedState.withLock { state -> Bool in
            if state.isStarted {
                return true
            }
            state.isStarted = true
            return false
        }
        guard !alreadyStarted else {
            return
        }

        let mappings = Self.platformNotificationMappings()
        var registeredTokens: [NotificationTokenBox] = []
        registeredTokens.reserveCapacity(mappings.count)

        for (notificationName, event) in mappings {
            let token = notificationCenter.addObserver(
                forName: notificationName,
                object: nil,
                queue: nil
            ) { [weak self] _ in
                self?.dispatch(event)
            }
            registeredTokens.append(NotificationTokenBox(token: token))
        }

        let immutableTokens = registeredTokens
        let overflowTokens = lockedState.withLock { state -> [NotificationTokenBox] in
            if state.isStarted {
                state.notificationTokens = immutableTokens
                return []
            }
            return immutableTokens
        }

        for box in overflowTokens {
            notificationCenter.removeObserver(box.token)
        }
    }

    /// Stops observing platform notifications. Registered observer closures are retained
    /// unless explicitly removed with ``removeObserver(_:)``.
    ///
    /// Thread affinity: safe to call from any thread; idempotent.
    public func stop() {
        let tokensToRemove = lockedState.withLock { state -> [NotificationTokenBox] in
            state.isStarted = false
            let existing = state.notificationTokens
            state.notificationTokens.removeAll()
            return existing
        }

        for box in tokensToRemove {
            notificationCenter.removeObserver(box.token)
        }
    }

    /// Registers a sendable callback invoked whenever an Apple lifecycle event occurs.
    ///
    /// Thread affinity: safe from any thread; callback may fire on any thread.
    /// Ownership: returns a token used to unregister via ``removeObserver(_:)``.
    @discardableResult
    public func addObserver(
        _ callback: @escaping @Sendable (ObserveAppleLifecycleEvent) -> Void
    ) -> ObserveAppleLifecycleObserverToken {
        lockedState.withLock { state in
            let tokenValue = state.nextTokenValue
            state.nextTokenValue &+= 1
            state.observers[tokenValue] = callback
            return ObserveAppleLifecycleObserverToken(rawValue: tokenValue)
        }
    }

    /// Unregisters a previously registered observer token.
    public func removeObserver(_ token: ObserveAppleLifecycleObserverToken) {
        lockedState.withLock { state in
            _ = state.observers.removeValue(forKey: token.rawValue)
        }
    }

    /// Removes all registered observer callbacks.
    public func removeAllObservers() {
        lockedState.withLock { state in
            state.observers.removeAll()
        }
    }

    /// Dispatches a lifecycle event directly (used by notification handlers and deterministic tests).
    public func dispatch(_ event: ObserveAppleLifecycleEvent) {
        typealias Callback = @Sendable (ObserveAppleLifecycleEvent) -> Void
        let callbacks: [Callback] = lockedState.withLock { state in
            switch event {
            case .didBecomeActive, .willEnterForeground:
                state.currentState = .active
            case .willResignActive:
                state.currentState = .inactive
            case .didEnterBackground:
                state.currentState = .background
            case .willTerminate:
                state.currentState = .terminated
            }
            return Array(state.observers.values)
        }

        for callback in callbacks {
            callback(event)
        }
    }

    private static func platformNotificationMappings()
        -> [(Notification.Name, ObserveAppleLifecycleEvent)] {
        #if canImport(UIKit) && os(iOS)
        return [
            (UIApplication.didBecomeActiveNotification, .didBecomeActive),
            (UIApplication.willResignActiveNotification, .willResignActive),
            (UIApplication.didEnterBackgroundNotification, .didEnterBackground),
            (UIApplication.willEnterForegroundNotification, .willEnterForeground),
            (UIApplication.willTerminateNotification, .willTerminate),
        ]
        #elseif canImport(AppKit) && os(macOS)
        return [
            (NSApplication.didBecomeActiveNotification, .didBecomeActive),
            (NSApplication.willResignActiveNotification, .willResignActive),
            (NSApplication.didHideNotification, .didEnterBackground),
            (NSApplication.didUnhideNotification, .willEnterForeground),
            (NSApplication.willTerminateNotification, .willTerminate),
        ]
        #else
        return []
        #endif
    }
}
