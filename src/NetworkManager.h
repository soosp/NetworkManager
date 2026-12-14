/*
 * Header-only: the Arduino IDE compiles libraries separately from the sketch, so
 * a precompiled unit would not see the configuration macros you define — being
 * header-only, the library is compiled with each includer's macros instead.
 * In a multi-file project, define those macros globally so every translation
 * unit agrees (see the README, "Where to define these").
 */
 
#pragma once

// -----------------------------------------------------------------------------
// Adapter-table size and reconnect timeout — settled BEFORE the includes.
//
// NetworkManagerCore.h carries its own #ifndef fallbacks for both, because it is
// also compiled on its own (see test/nm_harness.cpp) and must stand up without
// this header. Whichever file a translation unit reaches first decides, so these
// have to stay above the include below — under it, the Core's fallbacks win and
// the values here never take effect, silently and without a diagnostic.
//
// Keep the two sets of fallbacks in step: they are duplicated on purpose (the
// Core has no dependency to inherit them from), not by accident.
// -----------------------------------------------------------------------------
#ifndef NETWORK_MANAGER_MAX_ADAPTERS
#   define NETWORK_MANAGER_MAX_ADAPTERS 2
#endif

// Checked here rather than after the includes: the Core sizes StateView's arrays
// from this macro, so an out-of-range value has to be rejected before it does.
#if (NETWORK_MANAGER_MAX_ADAPTERS < 1) || (NETWORK_MANAGER_MAX_ADAPTERS > 8)
#   error "NETWORK_MANAGER_MAX_ADAPTERS must be in the [1, 8] range!"
#endif

#ifndef NETWORK_MANAGER_RECONNECT_TIMEOUT
#   define NETWORK_MANAGER_RECONNECT_TIMEOUT 60000
#endif

#if defined(ARDUINO_ARCH_ESP32)
// Before anything else, and before this header declares a reference called
// NetworkManager: the core has a class of that name (libraries/Network, global
// instance Network), and a name can only be shared if the class is declared
// first. The adapters include this header too and use Network.onEvent(), so it
// costs nothing — but it must not be left to them, because a sketch is free to
// include this file before any adapter.
#include <Network.h>
#endif

#include "NetworkAdapter.h"        // brings in NetworkProfile.h, and with it
                                  // NTP_PROFILE_ENABLED — so this include
                                  // has to come before the test below
#include "NetworkManagerCore.h"   // pure decision logic (host-testable, no Arduino)

#if NTP_PROFILE_ENABLED
#  include <NtpProfile.h>          // the servers, as a device-level setting
#endif

#ifndef NETWORK_MANAGER_PROBE_INTERVAL
#   define NETWORK_MANAGER_PROBE_INTERVAL 30000
#endif

#ifndef NETWORK_MANAGER_MUTEX_TIMEOUT
#   define NETWORK_MANAGER_MUTEX_TIMEOUT 1000
#endif

// NTP sync interval in milliseconds. Matches the ESP-IDF default of one hour,
// so on ESP an application that never calls setNtpSyncInterval() sees the same
// cadence as before. The SNTP minimum is 15 s (RFC 4330): lower values are
// clamped up to 15000 on every platform — by ESP-IDF/lwIP on ESP, and by local
// NTP implementation on AVR, both to honour the RFC and to avoid hammering
// public NTP pools.
#ifndef NETWORK_MANAGER_DEFAULT_NTP_SYNC_INTERVAL
#   define NETWORK_MANAGER_DEFAULT_NTP_SYNC_INTERVAL 3600000UL
#endif

// AVR only: after the server address is resolved, a failed sync (no reply, bad
// timestamp, socket error) is retried after this delay instead of the full sync
// interval, doubling on each consecutive failure up to _RETRY_MAX and resetting
// on success. A *resolution* failure is deliberately excluded (AVR DNS is
// blocking), so it keeps waiting the full sync interval. On ESP the SNTP
// retry/backoff is lwIP's own and these macros have no effect.
#ifndef NETWORK_MANAGER_DEFAULT_NTP_RETRY_INTERVAL
#   define NETWORK_MANAGER_DEFAULT_NTP_RETRY_INTERVAL 30000UL
#endif
#ifndef NETWORK_MANAGER_DEFAULT_NTP_RETRY_MAX
#   define NETWORK_MANAGER_DEFAULT_NTP_RETRY_MAX 300000UL
#endif

#ifndef ARDUINO_ARCH_AVR
#   include <atomic>
#endif
#if !defined(ARDUINO_ARCH_AVR) && !defined(ARDUINO_ARCH_ESP8266)
#   include <mutex>
#   include <chrono>
#endif

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
#   include <lwip/dns.h>            // dns_setserver() — hold the serving
                                  // interface's resolver; see _rememberDns()
#   include <lwip/ip_addr.h>        // ip_addr_t / IP_ADDR4
#endif


#if NTP_PROFILE_ENABLED
#   if defined(ARDUINO_ARCH_ESP32)
#       include <esp_sntp.h>
#   elif defined(ARDUINO_ARCH_ESP8266)
#       include <coredecls.h>
#       include <lwip/apps/sntp.h>  // sntp_servermode_dhcp() — DHCP option 42 NTP
                                    // (a no-op macro when not compiled into lwip2)
#   elif defined(ARDUINO_ARCH_AVR)
        // AVR has no SDK SNTP stack, so NetworkManager runs a tiny SNTP client
        // itself over UDP. NTP is transport-agnostic, but on AVR the only
        // interface type is Ethernet, so the client assumes EthernetUDP. If a
        // non-Ethernet AVR interface is ever added, this is where a transport
        // seam (e.g. a UDP client obtained from the active adapter) would go.
#       include <Ethernet.h>
#       include <Dns.h>
#       include <string.h>          // memset() for the SNTP request buffer
#   endif
#endif


/**
 * @brief Orchestrates multiple network adapters with priority-based fallback.
 *
 * Manages up to NETWORK_MANAGER_MAX_ADAPTERS adapters. Adapters are tried
 * in ascending priority order (lower value = higher priority). When the
 * active adapter fails, the next one is started automatically. When a
 * higher-priority adapter recovers, it takes over and the lower-priority
 * one is stopped.
 *
 * A single global instance is provided as NetworkManager.
 *
 * Usage:
 * @code
 * #include "NetworkManager.h"
 *
 * // ESP32 Ethernet — board-specific ETH_PHY_* definitions must come first
 * #define ETH_PHY_TYPE  ETH_PHY_LAN8720
 * #define ETH_PHY_ADDR  0
 * #define ETH_PHY_MDC   23
 * #define ETH_PHY_MDIO  18
 * #include <ETH.h>
 * #include "ESP32EthAdapter.h"
 * #include "ESP32WiFiAdapter.h"
 *
 * WiFiProfile      wifiProfile;
 * EthProfile       ethProfile;
 * ESP32WiFiAdapter wifiAdapter(wifiProfile);
 * ESP32EthAdapter  ethAdapter(ethProfile);
 *
 * void setup() {
 *     ethProfile.setPriority(0);
 *     wifiProfile.setPriority(1);
 *     NetworkManager.addAdapter(ethAdapter);
 *     NetworkManager.addAdapter(wifiAdapter);
 *     NetworkManager.onEvent([](NetworkManagerClass::Event e, NetworkAdapter& a) { ... });
 *     NetworkManager.onNtpSync([]() { ... });
 *     NetworkManager.begin();
 * }
 *
 * void loop() {
 *     NetworkManager.update();
 * }
 * @endcode
 *
 * @note On ESP32 Ethernet, ETH.h must be included before ESP32EthAdapter.h
 *       with the appropriate board-specific ETH_PHY_* definitions.
 *       See ESP32EthAdapter.h for details.
 * @note Adapter references must remain valid for the lifetime of the manager.
 * @note Do NOT register sntp_set_time_sync_notification_cb() (ESP32) or
 *       settimeofday_cb() (ESP8266) directly — these are used internally
 *       by NetworkManager for NTP synchronisation detection.
 * @note This class follows the Meyers' Singleton pattern. It is non-copyable,
 *       non-assignable, and provides thread-safe lazy initialization.
 */
class NetworkManagerClass {
public:
    /** @brief Default mutex acquisition timeout in milliseconds. */
    static constexpr uint32_t MUTEX_TIMEOUT = NETWORK_MANAGER_MUTEX_TIMEOUT;

    // -------------------------------------------------------------------------
    // Events
    // -------------------------------------------------------------------------

    /**
    * @brief High-level network events emitted to the application.
    *
    * CONNECTED    — an adapter obtained an IP address (first connection,
    *                a fallback/restore handoff is reported separately below,
    *                or the first connection after a DISCONNECTED reset).
    * DISCONNECTED — nothing has been connected for RECONNECT_TIMEOUT. This
    *                includes a boot where no interface ever came up: with
    *                nothing serving, a boot is just an outage that started at
    *                startup, and it is reported like any other. Emitted at most
    *                once per outage — it does not repeat every timeout while the
    *                outage lasts. Note: a working lower-priority FALLBACK is NOT
    *                reported as DISCONNECTED — only a genuine total outage is.
    *                The adapter passed to the callback is the interface that was
    *                last serving (the primary adapter if none ever served).
    * FALLBACK     — the active adapter failed; a lower-priority adapter
    *                took over and obtained an IP.
    * RESTORED     — a higher-priority adapter recovered and took over
    *                from a lower-priority one.
    * RECONNECTING — RESERVED, not currently emitted. Kept for API stability.
    *                The intuitive wiring ("emit when re-probing with nothing
    *                connected") fires during every ordinary fallback gap too,
    *                which is noise; a meaningful "total-outage retry" signal
    *                needs agreed semantics first. Left here so the enum value
    *                does not shift and existing switch statements keep compiling.
    */
    enum class Event : uint8_t {
        CONNECTED,
        DISCONNECTED,
        FALLBACK,
        RESTORED,
        RECONNECTING,
    };

    // -------------------------------------------------------------------------
    // Callbacks
    // -------------------------------------------------------------------------

    /**
     * @brief Callback type invoked on high-level network events.
     *
     * @param event   The event that occurred.
     * @param adapter The adapter that triggered the event.
     */
    using EventCb = void(*)(Event event, NetworkAdapter& adapter);

#if NTP_PROFILE_ENABLED
    /**
     * @brief Callback type invoked when NTP time synchronisation completes.
     *
     * Registered via onNtpSync(). On ESP32, the internal SNTP callback is
     * used; on ESP8266, settimeofday_cb() is used. Do not register these
     * platform callbacks directly — see class-level note. On AVR the manager's
     * own UDP SNTP client calls it.
     */
    using NtpSyncCb = void(*)();
#endif

    // -------------------------------------------------------------------------
    // Singleton
    // -------------------------------------------------------------------------

    // Delete copy constructor and assignment operator to ensure uniqueness
    NetworkManagerClass(const NetworkManagerClass&)            = delete;
    NetworkManagerClass& operator=(const NetworkManagerClass&) = delete;

    /**
     * @brief Returns the single instance of the class (Meyers' Singleton).
     *
     * The instance lives in the static data segment and is created on first
     * call, so there is no heap allocation and exactly one instance however
     * many translation units include this header.
     *
     * Sketches normally write NetworkManager.begin() and never call this. It is
     * public for the one case that needs it: a build that defines
     * NETWORK_MANAGER_NO_GLOBAL because the name is wanted for something else
     * (see the declaration of NetworkManager below).
     *
     * @return Reference to the singleton instance.
     */
    static NetworkManagerClass& instance() {
        static NetworkManagerClass _instance;
        return _instance;
    }

    /// @deprecated Older spelling of instance(); kept so that code written
    ///             against it still compiles. Prefer instance().
    static NetworkManagerClass& _getNetworkManagerInstance() { return instance(); }

    // -------------------------------------------------------------------------
    // Setup
    // -------------------------------------------------------------------------

    /**
    * @brief Registers an adapter with the manager.
    *
    * Adapters are tried in priority order (lower NetworkProfile::getPriority()
    * value = higher priority). If two adapters share the same priority value,
    * the tie is broken by registration order: the one passed to addAdapter()
    * first becomes the higher-priority one (and thus the primary, with the other
    * as its fallback). This is deterministic — _sortByPriority() is a stable
    * sort — but there is no load-balancing or round-robin between equal-priority
    * adapters; exactly one interface is active at a time. Assign distinct
    * priorities whenever the order between two interfaces actually matters.
    *
    * @note Adapters that would compete for the same underlying radio
    *       (e.g. multiple ESP32 WiFi STA profiles) are not currently
    *       supported for fallback/restore — only one such adapter can be
    *       active at a time (enforced via the adapter's static _activeCount),
    *       and the periodic higher-priority probe in update() cannot safely
    *       retry one without first tearing down the other. Safe combinations
    *       are adapters backed by independent hardware (e.g. ETH + WiFi).
    *
    * @param adapter Reference to the adapter to register. Must outlive
    *                the NetworkManagerClass instance.
    *
    * @note Call before begin(). The adapter table is treated as immutable once
    *       running: isConnected(), getActiveAdapter() and everything built on
    *       _getConnectedIndex() read it without a lock precisely because
    *       nothing writes it after begin(). Registering later would make those
    *       reads a race, not merely arrive late.
    */
    bool addAdapter(NetworkAdapter& adapter) {
        if (!_lock()) return false;
        bool ok = (_adapterCount < NETWORK_MANAGER_MAX_ADAPTERS);
        if (ok) {
            _adapters[_adapterCount++] = &adapter;
            _sortByPriority();
        }
        _unlock();
        return ok;
    }

    /**
     * @brief Registers a callback for high-level network events.
     *
     * Only one callback is supported. Pass nullptr to unregister.
     *
     * @param cb Function pointer to invoke on events.
     */
    void onEvent(EventCb cb) { _onEvent = cb; }

#if NTP_PROFILE_ENABLED
    /**
     * @brief Registers a callback invoked when NTP time synchronisation completes.
     *
     * On ESP32/ESP8266, the system SNTP callback is used internally to detect
     * synchronisation. Do NOT register your own sntp_set_time_sync_notification_cb()
     * (ESP32) or settimeofday_cb() (ESP8266) — it will override the NetworkManager's
     * internal handler and the NTP sync notification will not be delivered.
     *
     * On AVR it is invoked too. The manager runs its own minimal UDP SNTP
     * client there (see _avrNtpPoll()), so the callback means the same thing on
     * every platform: the clock has just been set from a server.
     *
     * Only one callback is supported. Pass nullptr to unregister.
     *
     * @param cb Function pointer to invoke on NTP synchronisation.
     */
    void onNtpSync(NtpSyncCb cb) { _onNtpSync = cb; }

    /**
     * @brief Returns the current time as a Unix epoch (seconds since 1970).
     *
     * Portable across all platforms; pairs with onNtpSync() ("time updated")
     * and isTimeValid() ("is the time usable yet").
     *
     * @note On ESP32/ESP8266 this is a thin compatibility wrapper over
     *       time(nullptr): the SDK already maintains the system clock, so
     *       native ESP code can just call time()/ctime() directly. The wrapper
     *       exists so cross-platform code can use one API on every target.
     *       On AVR there is no system clock, so the value is extrapolated from
     *       the last successful sync plus elapsed millis().
     *
     * @return Seconds since 1970-01-01 UTC, or 0 if no sync has happened yet.
     */
    uint32_t getEpoch() const {
        if (!isTimeValid()) return 0;
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
        return (uint32_t)time(nullptr);
#elif defined(ARDUINO_ARCH_AVR)
        // millis()-based extrapolation from the last sync. millis() wraps every
        // ~49.7 days; the unsigned subtraction stays correct across one wrap.
        return _syncEpoch + (uint32_t)((millis() - _syncMillis) / 1000UL);
#else
        return 0;
#endif
    }

    /**
     * @brief Reports whether the clock has been synchronised at least once.
     *
     * @return true once any NTP sync has succeeded; false until then.
     */
    bool isTimeValid() const { return _timeValid; }

    /**
     * @brief Names the profile the NTP servers are read from, device-wide.
     *
     * The common case: a device has one clock, so the servers it synchronises
     * from are its own property rather than any interface's. Set this once and
     * every interface uses it.
     *
     * Where interfaces must differ — one network offering a time server over
     * DHCP (option 42), another not — bind a profile to the adapter instead,
     * with NetworkAdapter::setNtpProfile(). An adapter's own profile wins over
     * this one, and unbound adapters keep using it, so the two mix freely.
     *
     * Per-interface has to be expressed on the adapter rather than by re-aiming
     * this pointer as the serving interface changes. The manager must know
     * whether to keep DHCP option 42 *before* it starts an interface, since
     * lwIP settles that during the handshake; at that moment the application
     * has not yet been told which interface is taking over, so anything set
     * here still describes the previous one.
     *
     * Takes effect on the next connect; call clearNtpProfile() to stop using one.
     *
     * @param profile Must outlive the manager's use of it.
     */
    void setNtpProfile(NtpProfile& profile) { _ntpProfile = &profile; }

    /**
     * @brief Stops reading servers from the device-level profile.
     *
     * Adapters with a profile of their own are unaffected. For the rest there
     * is then nothing configured, and no other source supplies servers: on the
     * next connect the manager finds nothing to point SNTP at and lets DHCP
     * provide one (option 42) instead, exactly as a profile that was set and
     * left empty would.
     */
    void clearNtpProfile() { _ntpProfile = nullptr; }

    /**
     * @brief Sets the NTP sync interval in milliseconds (all platforms).
     *
     * Values below 15 s are clamped up to 15 s (RFC 4330 minimum). The interval
     * is stored so a value set before begin() takes effect when NTP is first
     * configured. On ESP32 the change is applied live (the SNTP stack is
     * restarted); on AVR the stored value is picked up by the next poll cycle.
     *
     * @param ms Desired interval in milliseconds.
     *
     * @note ESP8266: lwip2 has no runtime interval setter, so this stored value
     *       only reaches the SNTP scheduler if the sketch includes
     *       NetworkManagerNtpSyncHook.h (in exactly one translation unit).
     *       Without that include the ESP8266 poll cadence stays at the lwip
     *       default (1 hour); the value is still stored and returned by
     *       getNtpSyncInterval(). This is a quirk of the ESP8266 SDK / lwip2.
     */
    void setNtpSyncInterval(uint32_t ms) {
        if (ms < 15000UL) ms = 15000UL;   // RFC 4330 floor, mirrored on every platform
        _ntpSyncInterval = ms;
#if defined(ARDUINO_ARCH_ESP32)
        esp_sntp_set_sync_interval(ms);
        esp_sntp_restart();               // no-op if SNTP is not running yet
#endif
        // ESP8266: lwip2 has no runtime interval setter. The interval reaches
        // lwip via the weak hook sntp_update_delay_MS_rfc_not_less_than_15000(),
        // which the sketch installs by including NetworkManagerNtpSyncHook.h in
        // one TU. It returns _ntpSyncInterval, applied on the next sync cycle.
        // AVR: _avrNtpPoll() reads _ntpSyncInterval directly.
    }

    /**
     * @brief Returns the configured NTP sync interval in milliseconds.
     *
     * @return Interval in milliseconds (never below 15000).
     *
     * @note ESP8266: this is the value NetworkManagerNtpSyncHook.h feeds to
     *       lwip2's SNTP scheduler. It always reflects what was set, but only
     *       changes the actual poll cadence when that hook header is included by
     *       the sketch (see setNtpSyncInterval()).
     */
    uint32_t getNtpSyncInterval() const { return _ntpSyncInterval; }
#endif

    /**
     * @brief Initialises the manager and starts the highest-priority adapter.
     *
     * Registers the internal state change callback on all adapters, then
     * calls start() on the highest-priority adapter.
     *
     * @return true if at least one adapter was started, false if no adapters
     *         are registered.
     */
    bool begin() {
        if (!_lock()) return false;
        bool ok = (_adapterCount != 0);
        if (ok) {
            for (uint8_t i = 0; i < _adapterCount; i++) {
                _adapters[i]->setOnStateChange(_onAdapterStateChange);
            }
#if NTP_PROFILE_ENABLED
#if defined(ARDUINO_ARCH_ESP32)
            sntp_set_time_sync_notification_cb(_ntpSyncCallback);
#elif defined(ARDUINO_ARCH_ESP8266)
            settimeofday_cb(_ntpSyncCallback);
#endif
#endif
        }
        _unlock();
#if NTP_PROFILE_ENABLED
        // Before start(), not after: the interface acts on this when it kicks
        // off its DHCP query, and lwIP decides from it whether to keep option 42
        // at all. Told afterwards, the offer has already been discarded.
        if (ok) _adapters[0]->setNtpFromDhcp(!_ntpConfiguredFor(0));
#endif
        if (ok) ok = _adapters[0]->_tryStart();
        return ok;
    }

    /**
     * @brief Stops all adapters and resets the manager state.
     */
    void end() {
        if (!_lock()) return;
        uint8_t count = _adapterCount;
        NetworkAdapter* snapshot[NETWORK_MANAGER_MAX_ADAPTERS];
        for (uint8_t i = 0; i < count; i++) {
            snapshot[i] = _adapters[i];
            // Clear callback while holding the mutex so that any in-flight
            // _handleStateChange() call on the event task either completes
            // before we clear it (and its stop()/start() will be deferred to
            // update(), which will never run again) or sees nullptr and returns
            // immediately. Either way, stop() below runs outside the mutex,
            // preventing a deadlock between the NetworkManager mutex and the
            // adapter's own mutex or the WiFi/ETH driver lock.
            snapshot[i]->setOnStateChange(nullptr);
        }
        // Reset all policy state via the Core, and clear any deferred stops so a
        // later begin() starts from a clean slate. Done under the lock so it
        // cannot race with an in-flight _handleStateChange() on the event task.
        _core.reset();
        _eventQueueHead = 0;
        _eventQueueCount = 0;
        for (uint8_t i = 0; i < NETWORK_MANAGER_MAX_ADAPTERS; i++) {
            _clearPendingStop(i);
        }
        _appliedIdx = -1;
        _unlock();
#if NTP_PROFILE_ENABLED
        _disableNtp();
#endif
        for (uint8_t i = 0; i < count; i++) {
            snapshot[i]->stop();
        }
    }

    /**
     * @brief Re-applies the profile of the given adapter, here and now.
     *
     * Stops the adapter if active, then restarts it with whatever the profile
     * currently holds. The stop and the start happen on the calling task, so
     * call this only from the task that drives update() — normally loop().
     *
     * From anywhere else, use NetworkAdapter::requestApply(), which sets a flag
     * and lets update() do the work on the right task. A web request handler is
     * the usual case: on ESP32 it runs on the async server's task, where tearing
     * an interface down is the cross-task hardware work the rest of this class
     * goes to some trouble to defer.
     *
     * The registration check is taken under the lock, but the restart is not:
     * this is not a critical section, and holding the mutex across stop()/start()
     * would deadlock against the state-change handler they trigger.
     *
     * @param adapter The adapter whose profile has changed.
     * @return true if the restart was initiated, false on mutex timeout or if
     *         the adapter is not registered.
     */
    bool applyProfile(NetworkAdapter& adapter) {
        if (!_lock()) return false;
        // Verify adapter is registered
        bool found = false;
        for (uint8_t i = 0; i < _adapterCount; i++) {
            if (_adapters[i] == &adapter) { found = true; break; }
        }
        _unlock();
        if (!found) return false;
        adapter.stop();
        return adapter._tryStart();
    }

    // -------------------------------------------------------------------------
    // Runtime
    // -------------------------------------------------------------------------

    /**
    * @brief Drives the manager and all adapter state machines.
    *
    * Must be called regularly from the main loop. On ESP32/ESP8266 this
    * is lightweight (adapters are event-driven); on AVR and modem adapters
    * this performs the actual polling.
    *
    * Pending stop/start operations are executed here to avoid recursive
    * calls from within event handler context.
    *
    * Also checks the reconnect timeout: if all adapters have been failing
    * for longer than NETWORK_MANAGER_RECONNECT_TIMEOUT milliseconds,
    * emits Event::DISCONNECTED.
    *
    * While a lower-priority adapter is active (FALLBACK state), periodically
    * retries the highest-priority inactive adapter — see NETWORK_MANAGER_
    * PROBE_INTERVAL. This is needed because there is no hardware event that
    * signals "a higher-priority interface might be available again" (e.g.
    * nothing tells us a WiFi AP that was down has come back up). Restricted
    * to adapters backed by independent hardware (see addAdapter() note);
    * retrying one of several adapters sharing a single radio is not safe
    * and is intentionally not attempted here.
    */
    void update() {
        // ---------------------------------------------------------------------
        // This runs on the LOOP TASK. The lock discipline below is the whole
        // basis for the Core needing no atomics: every Core call happens under
        // _mutex, and no hardware call (adapter update/start/stop) or user
        // callback ever happens while the lock is held.
        // ---------------------------------------------------------------------

        // (1) Drive each adapter's own state machine (DHCP timeout, AVR polling).
        // NOT under our lock: an adapter may synchronously transition to FAILED
        // here, which re-enters _handleStateChange() — and that takes _mutex.
        // Holding it now would self-deadlock (the mutex is non-recursive).
        for (uint8_t i = 0; i < _adapterCount; i++) {
            _adapters[i]->update();
        }

#if NTP_PROFILE_ENABLED && defined(ARDUINO_ARCH_AVR)
        // Drive the AVR SNTP client. Like the adapter updates above, this runs
        // on the loop task and outside our lock: it touches UDP/DNS hardware and
        // may invoke the onNtpSync callback, neither of which may hold _mutex.
        _avrNtpPoll();
#endif

        // (1.5) Deliver deferred user events + NTP (re)configuration on the
        // LOOP TASK. These were queued by _handleStateChange(), possibly on the
        // SDK network-event task. Running them here keeps arbitrary app callback
        // code and the SNTP stack off the small event-task stack. Drained before
        // the deferred stops below so a RESTORED event reaches the app before the
        // superseded adapter is torn down (preserving event-before-stop order).
        for (;;) {
            PendingEvent pe;
            if (!_lock()) break;
            bool have = _dequeueEvent(pe);
            _unlock();
            if (!have) break;
            if (pe.idx < 0 || pe.idx >= (int8_t)_adapterCount) continue;
            if (_onEvent) _onEvent(_mapEvent(pe.emit), *_adapters[pe.idx]);
        }

        // (2) Apply deferred stops. A stop() is the logical teardown of an
        // adapter (-> IDLE); it is hardware-touching and may fire its own
        // events, so it must run on the loop task and outside our lock. The
        // pending-stop bits are set by _handleStateChange() (FAILED teardown,
        // or RESTORED supersede) and are the single deferral mechanism for both.
        for (uint8_t i = 0; i < _adapterCount; i++) {
            if (_consumePendingStop(i)) {
                _adapters[i]->stop();
            }
        }

        // Everything that must follow the serving interface — the default route,
        // the DNS resolver and SNTP — is repaired here, keyed to the serving
        // adapter CHANGING. Keying it to "a stop happened in this update()" was
        // wrong: on a real link failure the stop is applied while nothing is
        // connected yet (idx < 0), and the replacement adapter connects only in
        // a later update(), so the repair was skipped entirely.
        int8_t idx = _getConnectedIndex();
        if (idx != _appliedIdx) {
            _appliedIdx = idx;

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
            if (idx >= 0) {
                _adapters[idx]->setDefaultRoute();   // route first — DNS is useless without it
                _rememberDns(*_adapters[idx]);
            } else {
                _forgetDns();
            }
#endif

#if NTP_PROFILE_ENABLED
            if (idx >= 0) _configureNtp(idx);
            else          _disableNtp();
#endif
        }

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
        // Hold the resolver against the other interfaces, which overwrite the
        // one shared table whenever they start or acquire a lease. Outside the
        // block above on purpose: the damage arrives while the serving adapter
        // is unchanged, so a repair keyed to that change never sees it.
        //
        // Once a second. This repairs damage rather than preventing it — the
        // window an application can fall into is bounded by this interval, not
        // closed by it.
        if (idx >= 0 && (millis() - _dnsCheckedAt) >= 1000) {
            _dnsCheckedAt = millis();
            if (_enforceDns()) {
#if NTP_PROFILE_ENABLED
                // Re-resolve and re-arm: lwIP retries a lost request on its
                // own, but a *name* that could not be resolved leaves the
                // client cycling on a server it never reached. Reconfiguring
                // starts the resolution again now that there is a resolver.
                _configureNtp(idx);
#endif
            }
        }
#endif

        // (3) Apply profile re-apply requests from other tasks (web UI etc.).
        for (uint8_t i = 0; i < _adapterCount; i++) {
            if (_adapters[i]->_consumePendingApply()) {
                applyProfile(*_adapters[i]);
            }
        }

        // (4) Ask the Core what to do now: probe and/or escalate to DISCONNECTED.
        // Snapshot is built BEFORE locking (it calls canProbe(), which may read
        // hardware such as ETH.linkUp() — kept out of the lock on principle).
        // The Core call itself is under the lock so its policy state stays
        // consistent against a concurrent event-task classification.
        NetworkManagerCore::StateView view = _snapshot();
        if (!_lock()) return;
        NetworkManagerCore::Decision d = _core.tick(view, millis());
        _unlock();

        // (5) Execute the Core's decision OUTSIDE the lock.
        //   - start() is a probe; it is hardware-touching but always originates
        //     here on the loop task, so it is run directly (never deferred).
        //   - DISCONNECTED is delivered to the application like any other event.
        if (d.startIdx >= 0 && d.startIdx < (int8_t)_adapterCount) {
#if NTP_PROFILE_ENABLED && defined(ARDUINO_ARCH_ESP8266)
            // Enable DHCP-provided NTP (option 42) capture BEFORE the adapter's
            // DHCP handshake starts, so the offered servers are stored as the
            // lease is acquired. Doing this only at CONNECTED (in _configureNtp)
            // is too late for the WiFi path — the handshake has already finished
            // and the option-42 data is gone, so DHCP-based NTP never syncs in
            // fallback. Set from the to-be-started adapter's own profile.
            sntp_servermode_dhcp(
                _ntpConfiguredFor(d.startIdx) ? 0 : 1);
#endif
#if NTP_PROFILE_ENABLED
            _adapters[d.startIdx]->setNtpFromDhcp(
                !_ntpConfiguredFor(d.startIdx));
#endif
            _adapters[d.startIdx]->_tryStart();
        }
        // The adapter passed to the callback is the interface that was last
        // serving before the outage (the primary adapter if none ever served).
        if (d.emit == NetworkManagerCore::Event::DISCONNECTED &&
            _onEvent && d.emitIdx >= 0 && d.emitIdx < (int8_t)_adapterCount) {
            _onEvent(_mapEvent(d.emit), *_adapters[d.emitIdx]);
        }
    }

    // -------------------------------------------------------------------------
    // Status
    // -------------------------------------------------------------------------

    // Neither of the two getters below takes _mutex, and the reason is worth
    // stating because the lock used to be there and its absence should not read
    // as an oversight. Both do nothing but call _getConnectedIndex() and hand
    // back what it found, and that rests on exactly three things:
    //
    //   1. _adapterCount and _adapters are written only by addAdapter(), which
    //      the API requires before begin(). After that the table is immutable.
    //   2. NetworkAdapter::_state is atomic, so reading it across tasks is a
    //      defined load. The manager's mutex never helped here anyway — states
    //      are written under each *adapter's* own mutex, not this one.
    //   3. Neither result is a reservation. Both are point-in-time answers that
    //      may be false the instant they return — including in the window
    //      between reading the state and returning it, where a failover can
    //      land. A lock never closed that window: the value escapes before the
    //      caller acts on it, so locking shortened the gap by a few
    //      instructions while the caller's use of the result — a getStatus(),
    //      a whole statusToJson() — stayed outside it regardless. Closing it
    //      would mean holding _mutex across caller code, which this class does
    //      not do (see the lock discipline in update() and
    //      _handleStateChange()).
    //
    //      The worst outcome is a stale but intact adapter: idx cannot go out
    //      of range (1), the pointer cannot dangle (addAdapter() requires each
    //      adapter to outlive the manager), so a caller that has just missed a
    //      failover calls into an adapter that answers honestly for itself —
    //      0.0.0.0 from a torn-down one, false from its getLinkInfo(). A stale
    //      answer, not a corrupt one.
    //
    // Holding it was not merely wasted work but actively wrong: on a _lock()
    // timeout these reported "not connected" and "no active adapter", which are
    // answers about the network, not about a lock this class failed to acquire.
    //
    // Put the lock back if any of the three stops holding — in particular if
    // adapters ever become addable or removable after begin(), which breaks (1)
    // and makes the table read a genuine race. That is the change to watch for.

    /**
     * @brief Returns true if any adapter is in CONNECTED state.
     *
     * Safe from any task and takes no lock (see the note above). The answer is
     * a point-in-time reading: it may stop being true the moment it returns.
     */
    bool isConnected() const {
        return _getConnectedIndex() >= 0;
    }

    /**
     * @brief Returns a pointer to the currently active (CONNECTED) adapter,
     *        or nullptr if none is connected.
     *
     * For reaching the serving adapter's public interface now — not for keeping.
     * The adapter that is serving changes on every fallback and restore, so a
     * stored pointer goes on naming the interface that *was* serving, and calls
     * through it act on a torn-down one. Ask again each time instead. Storing
     * the index rather than the pointer buys nothing: the adapter table is fixed
     * after begin(), so a stale index resolves to exactly the same stale
     * adapter.
     *
     * The returned pointer is never dangling — addAdapter() requires each
     * adapter to outlive the manager — it is only, possibly, no longer the
     * active one. A failover can land between the state being read here and
     * the caller acting on the result; locking would not have prevented that,
     * only narrowed it (see the note above). The consequence is bounded: a
     * stale adapter still answers honestly for itself, so a caller that just
     * missed a handoff reads 0.0.0.0 rather than anything corrupt.
     *
     * Safe from any task and takes no lock (see the note above). nullptr means
     * nothing is connected, and nothing else — in particular it is not a lock
     * timeout, which is why this method does not take one.
     */
    NetworkAdapter* getActiveAdapter() const {
        const int8_t idx = _getConnectedIndex();
        return (idx >= 0) ? _adapters[idx] : nullptr;
    }

    /**
     * @brief Returns the live network snapshot of the currently active adapter.
     * @return The active adapter's NetworkStatus, or a disconnected snapshot
     *         (connected=false, all addresses 0.0.0.0) if none is connected.
     */
    NetworkStatus getStatus() const {
        NetworkAdapter* active = getActiveAdapter();
        return active ? active->getStatus() : NetworkStatus{};
    }

    /**
    * @brief Returns the IP address of the currently active adapter.
    * @return Assigned IP address, or IPAddress() (0.0.0.0) if not connected.
    */
    IPAddress getLocalIP() const {
        NetworkAdapter* active = getActiveAdapter();
        return active ? active->getLocalIP() : IPAddress();
    }

    /**
     * @brief Subnet mask of the active adapter (0.0.0.0 if not connected).
     */
    IPAddress getSubnetMask() const {
        NetworkAdapter* active = getActiveAdapter();
        return active ? active->getSubnetMask() : IPAddress();
    }

    /**
     * @brief Default gateway of the active adapter (0.0.0.0 if not connected).
     */
    IPAddress getGatewayIP() const {
        NetworkAdapter* active = getActiveAdapter();
        return active ? active->getGatewayIP() : IPAddress();
    }

    /**
     * @brief DNS server @p i of the active adapter (0.0.0.0 if not connected).
     * @param i Index in [0, NetworkProfile::DNS_SERVER_COUNT); clamped to 0.
     */
    IPAddress getDns(uint8_t i = 0) const {
        NetworkAdapter* active = getActiveAdapter();
        return active ? active->getDns(i) : IPAddress();
    }

    /**
     * @brief Sets a device-level hostname on every adapter added so far.
     *
     * A hostname is a device identity rather than a per-interface property, so
     * this applies @p name to each added adapter's profile, giving one name for
     * whichever interface serves. It fans out over the adapters present at the
     * time of the call, so invoke it after addAdapter(); no hostname buffer is
     * held here (RAM-friendly on AVR), hence a later-added adapter keeps its own
     * default until set. An empty string resets each adapter to its generated
     * default.
     *
     * @param name Hostname to apply, or "" to reset to the default.
     * @return true if applied to every adapter; false if none were added or a
     *         profile rejected the value.
     */
    bool setHostname(const char* name) {
        bool ok = (_adapterCount != 0);
        for (uint8_t i = 0; i < _adapterCount; i++)
            ok = _adapters[i]->getProfile().setHostname(name) && ok;
        return ok;
    }

    /**
     * @brief Returns the hostname of the serving interface.
     *
     * The device's current identity: the hostname of the highest-priority
     * connected adapter, or the first adapter if none is connected. See
     * ConfigSource for ACTIVE vs FACTORY.
     *
     * @param buf    Destination buffer.
     * @param len    Capacity of @p buf.
     * @param source ConfigSource::ACTIVE (default) or ConfigSource::FACTORY.
     * @return true on success; false if no adapter has been added.
     */
    bool getHostname(char* buf, size_t len,
                     NetworkProfile::ConfigSource source =
                         NetworkProfile::ConfigSource::ACTIVE) const {
        if (_adapterCount == 0) return false;
        int8_t i = _getConnectedIndex();
        if (i < 0) i = 0;
        return _adapters[i]->getHostname(buf, len, source);
    }

    /**
     * @brief Returns the MAC address of the serving interface.
     *
     * Read-only at the manager level: a MAC is per-interface, so there is
     * deliberately no global setMac() — set it via the interface's profile
     * instead. Reports the highest-priority connected adapter, or the first
     * adapter if none is connected.
     *
     * @param mac    Destination buffer (MAC_LEN bytes).
     * @param source ConfigSource::ACTIVE (default) or ConfigSource::FACTORY.
     * @return true on success; false if no adapter has been added.
     */
    bool getMac(NetworkProfile::MACAddress mac,
                NetworkProfile::ConfigSource source =
                    NetworkProfile::ConfigSource::ACTIVE) const {
        if (_adapterCount == 0) return false;
        int8_t i = _getConnectedIndex();
        if (i < 0) i = 0;
        return _adapters[i]->getMac(mac, source);
    }

#if NTP_PROFILE_ENABLED
    /**
     * @brief Copies the currently selected NTP server @p i into @p out.
     *
     * Unlike the address getters, NTP is a configured value rather than a live
     * netif property, so it comes from the NtpProfile handed over with
     * setNtpProfile() — a device-level setting — and not from the status
     * snapshot, nor from any adapter's own profile. Without such a profile
     * there is nothing to report and this returns false.
     *
     * "Currently selected" rather than simply "configured", because the profile
     * is a pointer the application may re-aim: swapping profiles per interface
     * from an event handler is a supported pattern (see setNtpProfile()). This
     * reports whichever profile is in effect now — after a handoff the serving
     * interface's, after an outage the last serving interface's.
     *
     * No connection is required. The servers are persisted configuration and
     * stay knowable while everything is down; reporting them only while
     * connected hid the settings exactly when they were most worth showing.
     * This matches getHostname() and getMac(), the library's other configured
     * getters; getLocalIP() and friends require a connection because a live
     * netif property genuinely does not exist without one.
     *
     * See getActiveNtpName()/getActiveNtpIP() for what the SNTP client is
     * actually using, which may differ: with no server configured the manager
     * lets DHCP supply one (option 42), and that never appears here.
     *
     * @param i   NTP index in [0, NtpProfile::SERVER_COUNT).
     * @param out Caller buffer for the server FQDN/IP string.
     * @param len Size of @p out.
     * @return true if a non-empty name was copied; false if @p out is null,
     *         @p len is 0, no profile is set, or slot @p i is unused. A name
     *         too long for @p out is truncated to fit and still reports true —
     *         size @p out at Host::MAX_FQDN_SIZE to rule that out.
     */
    bool getNtp(uint8_t i, char* out, size_t len) const {
        if (!out || !len) return false;     // _ntpServerAtFor() and the test
        out[0] = '\0';                      // below both dereference out
        int8_t idx = _getConnectedIndex();  // as getHostname()/getMac() do:
        if (idx < 0) idx = 0;               // fall back to the primary
        _ntpServerAtFor(idx, i, out, len);
        return out[0] != '\0';
    }

    /**
     * @brief Copies the *active* SNTP server name for slot @p i into @p out.
     *
     * Unlike NtpProfile::getServer() — which returns what was configured —
     * this reads the live SNTP client, so it also reflects DHCP-provided
     * servers (option 42). A name is present for host-name servers (e.g.
     * "pool.ntp.org") and empty for numeric servers (DHCP delivers addresses);
     * use getActiveNtpIP() for those. Reads the SNTP stack live, so no adapter
     * or lock is involved.
     *
     * @param i   Server slot index.
     * @param out Caller buffer for the name.
     * @param len Size of @p out.
     * @return true if a non-empty name and not IP address was copied;
     *         false otherwise (out is "").
     */
    bool getActiveNtpName(uint8_t i, char* out, size_t len) const {
        if (!out || !len) return false;
        out[0] = '\0';
#if defined(ARDUINO_ARCH_ESP32)
        const char* n = esp_sntp_getservername(i);
#elif defined(ARDUINO_ARCH_ESP8266)
        const char* n = sntp_getservername(i);
#elif defined(ARDUINO_ARCH_AVR)
        // AVR keeps no SNTP name registry; report the active profile's name.
        char nbuf[Host::MAX_FQDN_SIZE];
        const int8_t idx = _getConnectedIndex();
        const char* n = nullptr;
        if (idx >= 0) { _ntpServerAtFor(idx, i, nbuf, sizeof(nbuf));
                        if (nbuf[0] != '\0') n = nbuf; }
#else
        const char* n = nullptr;
#endif
        if (!n || n[0] == '\0' || Host::parseIp(n)) return false;
        strncpy(out, n, len - 1);
        out[len - 1] = '\0';
        return true;
    }

    /**
     * @brief The *active* (resolved or numeric) SNTP server address for slot @p i.
     *
     * Reads the live SNTP client, so it reflects both DHCP-provided numeric
     * servers and the address a host-name server currently resolves to — which
     * can change as a pool rotates. Returns 0.0.0.0 if the slot is unset or a
     * host name has not been resolved yet.
     */
    IPAddress getActiveNtpIP(uint8_t i) const {
#if defined(ARDUINO_ARCH_ESP32)
        const ip_addr_t* a = esp_sntp_getserver(i);
        if (a && !ip_addr_isany(a)) return IPAddress(ip4_addr_get_u32(ip_2_ip4(a)));
#elif defined(ARDUINO_ARCH_ESP8266)
        const ip_addr_t* a = sntp_getserver(i);
        if (a && !ip_addr_isany(a)) return IPAddress(ip4_addr_get_u32(ip_2_ip4(a)));
#elif defined(ARDUINO_ARCH_AVR)
        // AVR minimal client resolves a single server; expose it once known.
        if (i == 0 && _avrNtpServerKnown) return _avrNtpServerIp;
#else
        (void)i;
#endif
        return IPAddress();
    }
#endif

    /**
     * @brief Worst-case length (excluding NUL) of statusToJson() output.
     *
     * Covers the fixed fields plus, when NTP is enabled, one active NTP server
     * whose name may be a full-length FQDN. Use STATUS_JSON_SIZE to size a buffer.
     */
    static constexpr size_t STATUS_JSON_LEN =
        // 200 for the fixed fields, 27 for ,"mac":"AA:BB:CC:DD:EE:FF"
        227
        // ,"link":{"ssid":"<escaped>","rssi":-100,"bssid":"XX:..:XX","channel":165}
        // Worst case: every SSID byte escaped as \uXXXX (6 chars each).
        + (LinkInfo::MAX_SSID_SIZE * 6 + 80)
#if NTP_PROFILE_ENABLED
        + NtpProfile::SERVER_COUNT * (Host::MAX_FQDN_LEN + 48)
#endif
        ;
    /** @brief Buffer size (including NUL) for statusToJson(). */
    static constexpr size_t STATUS_JSON_SIZE = STATUS_JSON_LEN + 1;

    /**
     * @brief Serialises the active network status as a compact JSON object.
     *
     * Intended for a web server or MQTT payload. Writes into a caller buffer
     * (no heap, no String); size it with STATUS_JSON_SIZE. The object always
     * contains interface, connected, ip, mask, gw and a dns array (populated
     * slots only). With @p includeNtp, an \"ntp\" object is appended carrying the
     * overall synced flag and a \"servers\" array of the live SNTP servers (up to
     * NtpProfile::SERVER_COUNT). Each server reports its live name and its
     * resolved/numeric ip; a DHCP-provided server shows an empty name.
     *
     * Example (includeNtp = true):
     * {\"interface\":\"eth\",\"connected\":true,\"mac\":\"AA:BB:CC:DD:EE:FF\",
     *  \"ip\":\"172.20.11.78\",
     *  \"mask\":\"255.255.0.0\",\"gw\":\"172.20.0.1\",
     *  \"dns\":[\"172.20.0.121\",\"172.20.0.122\"],
     *  \"ntp\":{\"synced\":true,\"servers\":[
     *     {\"name\":\"pool.ntp.org\",\"ip\":\"162.159.200.1\"},
     *     {\"name\":\"\",\"ip\":\"172.20.0.121\"}]}}
     *
     * @param out        Destination buffer.
     * @param len        Size of @p out.
     * @param includeNtp When true, append the live \"ntp\" object.
     * @return Number of characters written (excluding NUL), or 0 on error/overflow
     *         (in which case @p out is set to an empty string).
     */
    size_t statusToJson(char* out, size_t len, bool includeNtp = false) const {
        if (!out || len == 0) return 0;
        out[0] = '\0';
        const NetworkStatus s = getStatus();
        char buf[64];
        char ipStr[16];
        bool ok = true;

        ok = ok && _jsonCat(out, "{", len);
        const char* ifn =
            (s.interfaceType == NetworkProfile::InterfaceType::ETH)  ? "eth"  :
            (s.interfaceType == NetworkProfile::InterfaceType::WIFI) ? "wifi" : "unknown";
        ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR("\"interface\":\"%s\",\"connected\":%s"),
                 ifn, s.connected ? "true" : "false"), sizeof(buf));
        ok = ok && _jsonCat(out, buf, len);
        // From the snapshot, not from a second getMac() call: that would run the
        // adapter selection again, and the two selections differ — getStatus()
        // returns an empty snapshot when nothing is connected, while getMac()
        // falls back to the first adapter. The MAC would then describe an
        // interface the addresses below it do not.
        //
        // The device's own address, which is not the BSSID further down: that
        // identifies the access point, this identifies the device. It is what a
        // DHCP lease table or a router's client list is searched by. All zeros
        // means no adapter produced this snapshot, so the field is omitted
        // rather than emitted empty.
        bool hasMac = false;
        for (uint8_t i = 0; i < NetworkProfile::MAC_LEN; i++)
            if (s.mac[i]) { hasMac = true; break; }
        if (hasMac) {
            char macStr[18];
            ok = ok && NetworkProfile::macToStr(macStr, sizeof(macStr), s.mac);
            ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR(",\"mac\":\"%s\""),
                        macStr), sizeof(buf));
            ok = ok && _jsonCat(out, buf, len);
        }

        ok = ok && NetworkProfile::ipToStr(ipStr, sizeof(ipStr), s.localIP);
        ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR(",\"ip\":\"%s\""), ipStr), sizeof(buf));
        ok = ok && _jsonCat(out, buf, len);
        ok = ok && NetworkProfile::ipToStr(ipStr, sizeof(ipStr), s.subnetMask);
        ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR(",\"mask\":\"%s\""), ipStr), sizeof(buf));
        ok = ok && _jsonCat(out, buf, len);
        ok = ok && NetworkProfile::ipToStr(ipStr, sizeof(ipStr), s.gateway);
        ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR(",\"gw\":\"%s\""), ipStr), sizeof(buf));
        ok = ok && _jsonCat(out, buf, len);

        ok = ok && _jsonCat_P(out, PSTR(",\"dns\":["), len);
        bool first = true;
        for (uint8_t i = 0; i < NetworkProfile::DNS_SERVER_COUNT; i++) {
            if (s.dns[i] == IPAddress()) continue;
            ok = ok && NetworkProfile::ipToStr(ipStr, sizeof(ipStr), s.dns[i]);
            ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR("%s\"%s\""),
                        first ? "" : ",", ipStr), sizeof(buf));
            ok = ok && _jsonCat(out, buf, len);
            first = false;
        }
        ok = ok && _jsonCat_P(out, PSTR("]"), len);

        // Link details the active interface may have. Asked of the adapter, so
        // no interface-type switch here; an interface with none simply says so.
        LinkInfo li;
        NetworkAdapter* act = getActiveAdapter();
        if (act && act->getLinkInfo(li)) {
            ok = ok && _jsonCat_P(out, PSTR(",\"link\":{"), len);
            bool firstLink = true;
            if (li.hasSsid) {
                // Arbitrary bytes: escape, or an SSID with a quote in it breaks
                // the document. Appended in pieces rather than through buf,
                // which is far too small for a fully escaped SSID.
                char esc[LinkInfo::MAX_SSID_SIZE * 6];
                json_escape(esc, sizeof(esc), li.ssid);
                ok = ok && _jsonCat_P(out, PSTR("\"ssid\":\""), len);
                ok = ok && _jsonCat(out, esc, len);
                ok = ok && _jsonCat_P(out, PSTR("\""), len);
                firstLink = false;
            }
            if (li.hasRssi) {
                ok = ok && json_fitted(snprintf_P(buf, sizeof(buf),
                                PSTR("%s\"rssi\":%d"), firstLink ? "" : ",",
                                (int)li.rssi), sizeof(buf));
                ok = ok && _jsonCat(out, buf, len);
                firstLink = false;
            }
            if (li.hasBssid) {
                ok = ok && json_fitted(snprintf_P(buf, sizeof(buf),
                                PSTR("%s\"bssid\":\"%02X:%02X:%02X:%02X:%02X:%02X\""),
                                firstLink ? "" : ",",
                                li.bssid[0], li.bssid[1], li.bssid[2],
                                li.bssid[3], li.bssid[4], li.bssid[5]), sizeof(buf));
                ok = ok && _jsonCat(out, buf, len);
                firstLink = false;
            }
            if (li.hasChannel) {
                ok = ok && json_fitted(snprintf_P(buf, sizeof(buf),
                                PSTR("%s\"channel\":%u"), firstLink ? "" : ",",
                                (unsigned)li.channel), sizeof(buf));
                ok = ok && _jsonCat(out, buf, len);
            }
            ok = ok && _jsonCat_P(out, PSTR("}"), len);
        }

#if NTP_PROFILE_ENABLED
        if (includeNtp) {
            ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR(",\"ntp\":{\"synced\":%s,\"servers\":["),
                                isTimeValid() ? "true" : "false"), sizeof(buf));
            ok = ok && _jsonCat(out, buf, len);
            char name[Host::MAX_FQDN_SIZE];
            bool firstNtp = true;
            for (uint8_t i = 0; i < NtpProfile::SERVER_COUNT; i++) {
                const bool hasName = getActiveNtpName(i, name, sizeof(name));
                if (!hasName) name[0] = '\0';   // no name: report an empty one,
                                                // not whatever was on the stack
                const IPAddress nip = getActiveNtpIP(i);
                if (!hasName && nip == IPAddress()) continue;   // unused slot
                // Appended in pieces, as the SSID above is, and for the same
                // reason: a server name is a full-length FQDN's worth of bytes,
                // which buf cannot hold. Formatted through buf, a name beyond
                // ~50 characters overflowed it, and since a short write fails
                // the whole build, one long name cost the entire document
                // rather than just its own field.
                ok = ok && _jsonCat_P(out, firstNtp ? PSTR("{\"name\":\"")
                                                    : PSTR(",{\"name\":\""), len);
                ok = ok && _jsonCatEsc(out, name, len);
                ok = ok && _jsonCat_P(out, PSTR("\""), len);
                ok = ok && NetworkProfile::ipToStr(ipStr, sizeof(ipStr), nip);
                ok = ok && json_fitted(snprintf_P(buf, sizeof(buf), PSTR(",\"ip\":\"%s\"}"),
                                     ipStr), sizeof(buf));
                ok = ok && _jsonCat(out, buf, len);
                firstNtp = false;
            }
            ok = ok && _jsonCat_P(out, PSTR("]}"), len);
        }
#else
        (void)includeNtp;
#endif
        ok = ok && _jsonCat(out, "}", len);

        if (!ok) { out[0] = '\0'; return 0; }
        return strlen(out);
    }

private:
    /**
     * @brief Bounded JSON append: concatenates @p src onto @p dst if it fits.
     *
     * Thin wrapper over json_catAtomic() (NetworkProfile's detail/json_tools.h),
     * shared with NetworkProfile's builder. Nothing is written when it does not
     * fit, which is what this builder relies on.
     *
     * @return false (without writing) if the result would not fit in @p len.
     */
    static bool _jsonCat(char* dst, const char* src, size_t len) {
        return json_catAtomic(dst, src, len);
    }

    /**
     * @brief Program-space counterpart of _jsonCat().
     * @param src String to append, in program space (PSTR/PROGMEM).
     * @return false (without writing) if the result would not fit in @p len.
     */
    static bool _jsonCat_P(char* dst, PGM_P src, size_t len) {
        return json_catAtomic_P(dst, src, len);
    }

    /**
     * @brief Escaping append for arbitrary text, without a scratch buffer.
     *
     * Thin wrapper over json_cat_esc(). Unlike _jsonCat()/_jsonCat_P() this one
     * is NOT atomic: an over-long @p src leaves what fit and reports false. That
     * is fine here and only here — statusToJson() discards @p dst wholesale the
     * moment any step reports false, so a partial append is never observed. Do
     * not reuse it in a builder that keeps going after a failure.
     *
     * @param src Text to escape and append, in RAM.
     * @return false if @p src did not fit (partial content left in @p dst).
     */
    static bool _jsonCatEsc(char* dst, const char* src, size_t len) {
        return json_cat_esc(dst, src, len);
    }
    
    NetworkManagerClass()  = default;   // Private constructor
    ~NetworkManagerClass() = default;   // Private destructor

    NetworkAdapter* _adapters[NETWORK_MANAGER_MAX_ADAPTERS] = {};
    uint8_t         _adapterCount                           = 0;
    EventCb         _onEvent                                = nullptr; ///< Set once before begin(); not modified at runtime.
    int8_t          _appliedIdx                             = -1;

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
    // The serving interface's resolver, held so it can be put back after another
    // interface overwrites the one shared table. Outside the NTP block below on
    // purpose: lwIP's single DNS table is trampled whether or not this build has
    // any NTP in it, and update() defends it under a plain ESP guard. Declared
    // under NTP_PROFILE_ENABLED, as these were, NTP_PROFILE_ENABLED=0 on an ESP
    // left update() referring to members that did not exist.
    IPAddress       _dnsWanted[DNS_MAX_SERVERS];
    uint32_t        _dnsCheckedAt                           = 0;
#endif

    #if NTP_PROFILE_ENABLED
    NtpSyncCb       _onNtpSync                              = nullptr; ///< Set once before begin(); not modified at runtime.

    // The servers, as a device-level setting. Both the ESP and the AVR path ask
    // through the two accessors below, so neither has to know where they live.
    NtpProfile* _ntpProfile = nullptr;

    /**
     * @brief The NTP servers that apply to adapter @p idx.
     *
     * An adapter's own profile wins; the device-level one is the fallback. Both
     * exist because the two answer different questions. A device with one clock
     * source sets it once on the manager and never thinks about interfaces. A
     * device whose networks differ — one offering a time server over DHCP, one
     * not — has to be able to say which is which, and has to be able to say it
     * *before* an interface starts, because lwIP settles the option-42 question
     * during the DHCP handshake. Only the adapter can carry that: at start time
     * the application has not yet been told which interface is taking over, so
     * a device-level profile necessarily still holds the previous one's answer.
     *
     * @param idx Adapter index; out-of-range yields the device-level profile.
     */
    NtpProfile* _ntpProfileFor(int8_t idx) const {
        if (idx >= 0 && idx < (int8_t)_adapterCount) {
            NtpProfile* own = _adapters[idx]->ntpProfile();
            if (own) return own;
        }
        return _ntpProfile;
    }

    /// True if adapter @p idx has any server configured. Nothing else supplies
    /// them, so no profile means no NTP.
    bool _ntpConfiguredFor(int8_t idx) const {
        NtpProfile* p = _ntpProfileFor(idx);
        return p && p->isConfigured();
    }

    /// Reads server @p i for adapter @p idx; leaves @p out empty for an unused
    /// slot. Tolerates a null/zero-length buffer so callers cannot fault it.
    void _ntpServerAtFor(int8_t idx, uint8_t i, char* out, size_t len) const {
        if (!out || !len) return;
        out[0] = '\0';
        NtpProfile* p = _ntpProfileFor(idx);
        if (p) p->getServer(i, out, len);
    }

    // Configured sync interval (ms). Stored on every platform: AVR's poll loop
    // reads it directly; ESP also pushes it into the SDK (see setNtpSyncInterval
    // and _configureNtp). Starts at the compile-time default.
    uint32_t        _ntpSyncInterval                        = NETWORK_MANAGER_DEFAULT_NTP_SYNC_INTERVAL;

    // True once at least one sync has succeeded. On ESP it is written from the
    // SDK's SNTP callback (a different task), so it is atomic there; on AVR it
    // is written and read only on the loop task, so a plain bool suffices.
#ifndef ARDUINO_ARCH_AVR
    std::atomic<bool> _timeValid{false};
#else
    bool              _timeValid = false;
#endif

#if defined(ARDUINO_ARCH_AVR)
    // ---- AVR minimal SNTP client state (loop task only; no atomics needed) ----
    enum class AvrNtpState : uint8_t { IDLE, WAIT_REPLY };

    EthernetUDP     _avrNtpUdp;                                ///< UDP socket, opened per sync and closed after.
    bool            _avrNtpOn            = false;              ///< Any server configured, from either source.
    IPAddress       _avrNtpServerIp;                           ///< Cached resolved server address.
    bool            _avrNtpServerKnown   = false;              ///< True once _avrNtpServerIp is valid.
    AvrNtpState     _avrNtpState         = AvrNtpState::IDLE;  ///< Request/reply state machine.
    bool            _avrNtpDue           = false;              ///< A sync has been requested (connect or interval).
    uint32_t        _avrNtpLastSyncMs    = 0;                  ///< millis() of last sync/attempt (0 = never).
    uint32_t        _avrNtpRetryInterval = 0;                  ///< Post-resolve backoff delay (0 = use sync interval).
    uint32_t        _avrNtpReqSentMs     = 0;                  ///< millis() the current request was sent.
    uint32_t        _syncEpoch           = 0;                  ///< Unix epoch captured at last sync.
    uint32_t        _syncMillis          = 0;                  ///< millis() captured at last sync (extrapolation base).

    static constexpr uint16_t AVR_NTP_LOCAL_PORT = 8888;       ///< Local UDP port for the client.
    static constexpr uint16_t AVR_NTP_SERVER_PORT = 123;       ///< Standard NTP port.
    static constexpr uint32_t AVR_NTP_REPLY_TIMEOUT_MS = 2000; ///< Give up waiting for a reply after this.
#endif
#endif

    // -------------------------------------------------------------------------
    // Decision engine + deferred-stop plumbing
    // -------------------------------------------------------------------------

    // All fallback/restore/reconnect POLICY lives in the Core. Its state is
    // touched only under _mutex (by _handleStateChange on the event task and by
    // update() on the loop task), which is why it needs no atomics of its own.
    NetworkManagerCore _core { NETWORK_MANAGER_RECONNECT_TIMEOUT };

    // Deferred-stop bits: one per adapter. Set by _handleStateChange() (event
    // handler context) when the Core asks to stop an adapter (FAILED teardown or
    // RESTORED supersede); consumed by update() on the loop task, which performs
    // the actual stop(). Centralising both kinds of stop in one bitmap keeps the
    // event task free of hardware teardown. These bits are genuine cross-task
    // communication, so on ESP32/ESP8266 they are atomic; on AVR plain values.
    //
    // This is the only deferred-stop mechanism, and the one place to add to if
    // another kind of stop appears. NetworkAdapter deliberately has no matching
    // per-adapter flag beside its _pendingApply: an apply is asked
    // for from outside, so its flag belongs to the adapter being asked, while a
    // stop is a Core decision arriving as Decision::stopIdx, which is already
    // here.
#ifndef ARDUINO_ARCH_AVR
    std::atomic<bool> _pendingStopBits[NETWORK_MANAGER_MAX_ADAPTERS] = {};
#else
    bool              _pendingStopBits[NETWORK_MANAGER_MAX_ADAPTERS] = {};
#endif

    /** @brief Marks an adapter to be stopped on the next update() (loop task). */
    void _requestStop(int8_t idx) {
        if (idx < 0 || idx >= NETWORK_MANAGER_MAX_ADAPTERS) return;
#ifndef ARDUINO_ARCH_AVR
        _pendingStopBits[idx].store(true);
#else
        _pendingStopBits[idx] = true;
#endif
    }
    /** @brief Atomically reads and clears the deferred-stop bit for an adapter. */
    bool _consumePendingStop(uint8_t idx) {
#if defined(ARDUINO_ARCH_ESP32)
        return _pendingStopBits[idx].exchange(false);
#elif defined(ARDUINO_ARCH_ESP8266)
        // Cooperative: non-atomic read-then-clear avoids __atomic_exchange (no
        // libatomic on xtensa-lx106); load/store still guarantee visibility.
        bool v = _pendingStopBits[idx].load(); _pendingStopBits[idx].store(false); return v;
#else
        bool v = _pendingStopBits[idx]; _pendingStopBits[idx] = false; return v;
#endif
    }
    /** @brief Clears the deferred-stop bit without acting on it (used by end()). */
    void _clearPendingStop(uint8_t idx) {
#ifndef ARDUINO_ARCH_AVR
        _pendingStopBits[idx].store(false);
#else
        _pendingStopBits[idx] = false;
#endif
    }

    // Deferred user-event queue. Populated by _handleStateChange() (event task
    // OR loop task) and drained by update() on the loop task, so the user event
    // callback — which runs arbitrary app code — never executes on the small SDK
    // event-task stack. Touched only under _mutex (like the Core), so it needs
    // no atomics. A small ring buffer avoids losing rapid transitions; on the
    // rare overflow the oldest queued event is dropped.
    struct PendingEvent {
        NetworkManagerCore::Event emit = NetworkManagerCore::Event::NONE;
        int8_t                    idx  = -1;
    };
    static constexpr uint8_t _EVENT_QUEUE_LEN = 8;
    PendingEvent _eventQueue[_EVENT_QUEUE_LEN];
    uint8_t      _eventQueueHead  = 0; ///< Touched only under _mutex.
    uint8_t      _eventQueueCount = 0; ///< Touched only under _mutex.

    /** @brief Enqueues a user event (call under _mutex). Drops the oldest if full. */
    void _enqueueEvent(NetworkManagerCore::Event e, int8_t idx) {
        if (e == NetworkManagerCore::Event::NONE) return;
        if (_eventQueueCount >= _EVENT_QUEUE_LEN) {
            _eventQueueHead = (uint8_t)((_eventQueueHead + 1) % _EVENT_QUEUE_LEN);
            _eventQueueCount--;
        }
        uint8_t tail = (uint8_t)((_eventQueueHead + _eventQueueCount) % _EVENT_QUEUE_LEN);
        _eventQueue[tail].emit = e;
        _eventQueue[tail].idx  = idx;
        _eventQueueCount++;
    }

    /** @brief Pops the oldest queued event (call under _mutex). False if empty. */
    bool _dequeueEvent(PendingEvent& out) {
        if (_eventQueueCount == 0) return false;
        out = _eventQueue[_eventQueueHead];
        _eventQueueHead = (uint8_t)((_eventQueueHead + 1) % _EVENT_QUEUE_LEN);
        _eventQueueCount--;
        return true;
    }

    /**
     * @brief Maps an adapter State to the Core's State.
     *
     * The two enums are deliberately separate types (the adapter base and the
     * pure Core know nothing of each other). They currently share the same
     * order, but mapping explicitly — rather than casting — means a future
     * reorder of either enum fails loudly here instead of silently feeding the
     * Core wrong states.
     */
    static NetworkManagerCore::State _mapState(NetworkAdapter::State s) {
        switch (s) {
            case NetworkAdapter::State::IDLE:       return NetworkManagerCore::State::IDLE;
            case NetworkAdapter::State::CONNECTING: return NetworkManagerCore::State::CONNECTING;
            case NetworkAdapter::State::CONNECTED:  return NetworkManagerCore::State::CONNECTED;
            case NetworkAdapter::State::FAILED:     return NetworkManagerCore::State::FAILED;
        }
        return NetworkManagerCore::State::IDLE;
    }

    /**
     * @brief Builds a Core StateView of the current adapter set.
     *
     * Reads each adapter's state (an atomic load, no lock) and canProbe()
     * (which may read hardware, e.g. ETH.linkUp()). The snapshot is a frozen
     * copy: the Core reasons about it without ever touching live adapters.
     */
    NetworkManagerCore::StateView _snapshot() const {
        NetworkManagerCore::StateView v;
        v.count = _adapterCount;
        for (uint8_t i = 0; i < _adapterCount; i++) {
            v.state[i]    = _mapState(_adapters[i]->getState());
            v.canProbe[i] = _adapters[i]->canProbe();
        }
        return v;
    }

    /** @brief Maps an internal Core event to the public NetworkManager event. */
    static Event _mapEvent(NetworkManagerCore::Event e) {
        switch (e) {
            case NetworkManagerCore::Event::CONNECTED:    return Event::CONNECTED;
            case NetworkManagerCore::Event::DISCONNECTED: return Event::DISCONNECTED;
            case NetworkManagerCore::Event::FALLBACK:     return Event::FALLBACK;
            case NetworkManagerCore::Event::RESTORED:     return Event::RESTORED;
            case NetworkManagerCore::Event::NONE:         break;  // never mapped — caller guards emit != NONE
        }
        // NONE / out-of-range: return a defined value. No default: above, so if a
        // new Core::Event is ever added, -Wswitch flags it here at compile time
        // (same exhaustiveness guarantee as _mapState).
        return Event::CONNECTED;
    }

    // -------------------------------------------------------------------------
    // Mutex
    // -------------------------------------------------------------------------

    // Real timed mutex only where there is preemptive concurrency (ESP32 and
    // the host-test build). On AVR (single-threaded) and ESP8266 (cooperative
    // scheduling) the lock is a no-op; the atomics above still guard flags
    // written from callback context.
#if !defined(ARDUINO_ARCH_AVR) && !defined(ARDUINO_ARCH_ESP8266)
    mutable std::timed_mutex _mutex;

    bool _lock() const {
        return _mutex.try_lock_for(
            std::chrono::milliseconds(MUTEX_TIMEOUT));
    }
    void _unlock() const { _mutex.unlock(); }
#else
    bool _lock()   const { return true; }
    void _unlock() const {}
#endif

    // -------------------------------------------------------------------------
    // Internal
    // -------------------------------------------------------------------------

    /**
     * @brief Sorts _adapters by profile priority (ascending).
     *
     * Called by addAdapter(). Insertion sort — suitable for small N.
     */
    void _sortByPriority() {
        // Insertion sort — stable, suitable for small N.
        // Caller must hold _mutex.
        for (uint8_t i = 1; i < _adapterCount; i++) {
            NetworkAdapter* key     = _adapters[i];
            uint8_t         keyPrio = key->getProfile().getPriority();
            int8_t          j       = (int8_t)i - 1;
            while (j >= 0 && _adapters[j]->getProfile().getPriority() > keyPrio) {
                _adapters[j + 1] = _adapters[j];
                j--;
            }
            _adapters[j + 1] = key;
        }
    }

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
    /**
     * @brief Records the serving interface's resolver so it can be put back.
     *
     * lwIP keeps **one** DNS table for the whole stack, so whichever interface
     * touched it last owns it — including one that is merely *trying* to
     * connect. On ESP32 `WiFi.begin()` clears the table outright, before
     * association, and leaves it empty for the better part of a second; on both
     * platforms an arriving lease overwrites whatever the serving interface had.
     * A primary that keeps retrying and never connects therefore strips DNS from
     * the interface actually carrying traffic: routing stays perfect and nothing
     * resolves by name.
     *
     * Reading the table back cannot repair that — it is the very thing that gets
     * overwritten. Hence capturing the value while it is still ours, and putting
     * it back whenever the table disagrees.
     *
     * The gateway needs none of this: it lives per netif, and no other
     * interface's lease moves it.
     */
    void _rememberDns(NetworkAdapter& adapter) {
        NetworkProfile::NetworkConfig cfg;
        const bool haveCfg = adapter.getProfile().getConfig(cfg);
        NetworkStatus s    = adapter.getStatus();

        for (uint8_t i = 0; i < NetworkProfile::DNS_SERVER_COUNT && i < DNS_MAX_SERVERS; i++) {
            // Static: the profile is authoritative and stays right however often
            // the table is trampled. DHCP: the table is correct at this instant,
            // the lease having just been applied, so this is the one chance to
            // capture it.
            _dnsWanted[i] = (haveCfg && !cfg.dhcp) ? cfg.dns[i] : s.dns[i];
        }
        _enforceDns();
    }

    /**
     * @brief Restores the remembered servers if the table has drifted.
     *
     * An empty remembered value asserts nothing: "this network provides no DNS"
     * is a real state rather than damage, and must not be fought over on every
     * cycle.
     *
     * @return true if anything had to be put back.
     */
    bool _enforceDns() {
        bool restored = false;
        for (uint8_t i = 0; i < NetworkProfile::DNS_SERVER_COUNT && i < DNS_MAX_SERVERS; i++) {
            if (_dnsWanted[i] == IPAddress(0, 0, 0, 0)) continue;

            // Read back the same way the rest of this file does, so the two
            // directions cannot disagree about byte order.
            const ip_addr_t* cur  = dns_getserver(i);
            const IPAddress  have = (cur && !ip_addr_isany(cur))
                                  ? IPAddress(ip4_addr_get_u32(ip_2_ip4(cur)))
                                  : IPAddress();
            if (have == _dnsWanted[i]) continue;

            ip_addr_t a;
            IP_ADDR4(&a, _dnsWanted[i][0], _dnsWanted[i][1],
                         _dnsWanted[i][2], _dnsWanted[i][3]);
            dns_setserver(i, &a);
            restored = true;
        }
        return restored;
    }

    /// Drops the remembered servers: with nothing serving there is nothing to
    /// defend, and a stale value would only fight the next interface to connect.
    void _forgetDns() {
        for (uint8_t i = 0; i < DNS_MAX_SERVERS; i++) _dnsWanted[i] = IPAddress();
    }
#endif

#if NTP_PROFILE_ENABLED
    /**
     * @brief Points SNTP at the configured servers.
     *
     * Takes no adapter: the servers are a device-level setting now, so what to
     * synchronise from does not depend on which interface came up. Still called
     * on connect, because that is when SNTP has to be (re)started.
     */
    void _configureNtp(int8_t idx) {
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
        if (!_ntpConfiguredFor(idx)) {
            configTime(0, 0, NULL, NULL, NULL);
        } else {
            static char ntp[NtpProfile::SERVER_COUNT][Host::MAX_FQDN_SIZE];

            // Pass only the slots that actually hold a server, compacted from
            // index 0. An empty slot must be handed to configTime() as NULL, not
            // as "": lwIP stores server names and cycles through them, and a DNS
            // lookup for an empty name fails, costing one full retry interval per
            // empty slot before a valid server is tried again. Compacting also
            // keeps the active-server accessors reporting from slot 0 upwards.
            const char* srv[3] = { NULL, NULL, NULL };
            uint8_t n = 0;
            for (uint8_t i = 0; i < NtpProfile::SERVER_COUNT && n < 3; i++) {
                _ntpServerAtFor(idx, i, ntp[i], Host::MAX_FQDN_SIZE);
                if (ntp[i][0] != '\0') srv[n++] = ntp[i];
            }
            configTime(0, 0, srv[0], srv[1], srv[2]);
        }
        // Use DHCP-provided NTP servers (option 42) when nothing is configured;
        // otherwise prefer the configured ones. Both interfaces already made
        // this choice once, before start(), because lwIP has to know before the
        // DHCP handshake. Re-asserting it here matters because that earlier
        // decision was necessarily made from whichever profile was in effect
        // then — with per-interface profiles swapped from an event handler, that
        // is the *previous* interface's, since the event that swaps them cannot
        // arrive until after the interface is up. This is the only point where
        // the setting can be brought into line with the profile actually in use.
        //
        // It does not rescue the lease that has already been handled: a server
        // offered in option 42 while the mode was off is not applied
        // retroactively. What it does is stop the two from staying out of step —
        // configured servers cannot be overwritten by a later renewal,
        // and an interface left without servers picks one up at its next
        // renewal instead of never.
#if defined(ARDUINO_ARCH_ESP8266)
        // The lwip2 hook compiles to a no-op macro when SNTP_GET_SERVERS_FROM_DHCP
        // is disabled in the build, so the call is always safe.
        sntp_servermode_dhcp(_ntpConfiguredFor(idx) ? 0 : 1);
#elif defined(ARDUINO_ARCH_ESP32)
        esp_sntp_servermode_dhcp(_ntpConfiguredFor(idx) ? false : true);
#endif
        // configTime() (re)starts SNTP at the IDF default cadence, so re-assert
        // any interval the application configured. The restart makes the new
        // interval take effect now rather than after the first default period.
#if defined(ARDUINO_ARCH_ESP32)
        esp_sntp_set_sync_interval(_ntpSyncInterval);
        esp_sntp_restart();
#endif
        // ESP8266: the poll interval reaches lwip via the weak hook the sketch
        // installs by including NetworkManagerNtpSyncHook.h (in one TU).
#elif defined(ARDUINO_ARCH_AVR)
        // Arm the AVR SNTP client for the network that just came up: drop any
        // cached server address (the name may resolve differently here), and
        // request a sync on the next update() iteration.
        _avrNtpOn          = _ntpConfiguredFor(idx);
        _avrNtpServerKnown   = false;
        _avrNtpRetryInterval = 0;                        // fresh connect -> normal cadence
        _avrNtpState       = AvrNtpState::IDLE;
        _avrNtpLastSyncMs  = 0;                          // 0 -> due immediately
        _avrNtpDue         = _avrNtpOn;
#endif
    }

    /**
     * @brief Pauses NTP while no adapter is connected. On the next connect,
     *        _configureNtp() re-arms it with a fresh cadence (backoff reset).
     */
    void _disableNtp() {
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
        configTime(0, 0, NULL, NULL, NULL);        // stop the lwIP SNTP client
#if defined(ARDUINO_ARCH_ESP8266)
        sntp_servermode_dhcp(0);
#endif
#elif defined(ARDUINO_ARCH_AVR)
        if (_avrNtpState == AvrNtpState::WAIT_REPLY) _avrNtpUdp.stop();  // release socket
        _avrNtpState   = AvrNtpState::IDLE;
        _avrNtpOn = false;                         // _avrNtpPoll() early-returns
        _avrNtpDue     = false;
#endif
    }
#endif

    /**
     * @brief Returns the index of the highest-priority CONNECTED adapter,
     *        or -1 if none.
     *
     * Needs no lock, and holding one would not help: the adapter states it
     * reads are written from the event task under each adapter's own mutex,
     * not this manager's, so _mutex synchronises nothing here. What it does
     * require is a stable adapter table, which addAdapter()'s "before begin()"
     * contract already guarantees — after begin(), _adapterCount and _adapters
     * are never written again.
     *
     * Each getState() is an atomic load, so the answer is a consistent
     * point-in-time reading rather than a reservation: an adapter may leave
     * CONNECTED the instant this returns. Callers that must act on the index
     * are expected to tolerate that (update() re-derives it every pass).
     */
    int8_t _getConnectedIndex() const {
        for (uint8_t i = 0; i < _adapterCount; i++) {
            if (_adapters[i]->getState() == NetworkAdapter::State::CONNECTED) {
                return (int8_t)i;
            }
        }
        return -1;
    }

    /**
     * @brief Handles adapter state changes and implements fallback/restore logic.
     *
     * Called by the static _onAdapterStateChange() trampoline. Delegates the
     * actual decision to the Core and executes the result. See the body for the
     * per-task lock discipline.
     *
     * @param adapter The adapter that changed state.
     * @param state   The new state.
     */
    void _handleStateChange(NetworkAdapter& adapter,
                                            NetworkAdapter::State state) {
        // ---------------------------------------------------------------------
        // This may run on EITHER task: the ESP32/ESP8266 network event task (for
        // GOT_IP / DISCONNECTED etc.) or the loop task (when adapter->update()
        // detects a DHCP timeout). Either way the rules are the same:
        //   - The Core is consulted under _mutex (so its policy state is
        //     consistent against the loop task's tick()).
        //   - Hardware actions (stop) are DEFERRED to update() via a pending bit,
        //     because calling teardown from the event task risks re-entrancy /
        //     stack overflow (e.g. WiFi.disconnect() firing more events).
        //   - The user event callback is fired synchronously here, outside the
        //     lock — exactly as before — so its delivery is never lost.
        // The Core only cares about CONNECTED and FAILED; IDLE/CONNECTING carry
        // no policy meaning, so they are ignored cheaply without locking.
        // ---------------------------------------------------------------------
        if (state != NetworkAdapter::State::CONNECTED &&
            state != NetworkAdapter::State::FAILED) {
            return;
        }

        int8_t idx = -1;
        for (uint8_t i = 0; i < _adapterCount; i++) {
            if (_adapters[i] == &adapter) { idx = (int8_t)i; break; }
        }
        if (idx < 0) return;

        // Snapshot before locking (canProbe() may read hardware). The Core
        // guarantees the one invariant we rely on for a CONNECTED event: this
        // adapter reads CONNECTED in the view, because _setState(CONNECTED) ran
        // before this callback.
        NetworkManagerCore::StateView view = _snapshot();

        if (!_lock()) return;
        NetworkManagerCore::Decision d =
            (state == NetworkAdapter::State::CONNECTED)
                ? _core.onConnected((uint8_t)idx, view, millis())
                : _core.onFailed((uint8_t)idx, view, millis());
        // Record the requested stop AND the user event as deferred work while
        // still under the lock; both are executed later by update() on the loop
        // task. Deferring the event (not only the stop) is essential: firing the
        // user callback synchronously here would run arbitrary app code — e.g.
        // getStatus() and Serial prints — deep inside the event chain on the
        // small SDK network-event task stack, which overflows it (observed as an
        // ESP32 'arduino_events' stack-canary panic). NTP (re)configuration is
        // deferred for the same reason (it also touches the SNTP stack).
        if (d.stopIdx >= 0) _requestStop(d.stopIdx);
        _enqueueEvent(d.emit, d.emitIdx);
        _unlock();
    }

    /**
     * @brief Static trampoline registered on all adapters as StateChangeCb.
     *
     * Forwards to NetworkManagerClass::_instance._handleStateChange().
     *
     * @param adapter The adapter that changed state.
     * @param state   The new state.
     */
    static void _onAdapterStateChange(NetworkAdapter& adapter,
                                      NetworkAdapter::State state) {
        instance()._handleStateChange(adapter, state);
    }

#if NTP_PROFILE_ENABLED
#if defined(ARDUINO_ARCH_ESP32)
    /**
     * @brief SNTP sync callback registered via sntp_set_time_sync_notification_cb().
     *
     * Invokes _onNtpSync if registered.
     *
     * @param tv Pointer to the synchronised time (unused).
     */
    static void _ntpSyncCallback(struct timeval* tv) {
        (void)tv;
        // Only report a genuine, completed SNTP sync — skip IN_PROGRESS steps
        // (e.g. under SNTP_SYNC_MODE_SMOOTH) so the callback always means "time
        // is now NTP-accurate", never a partial adjustment.
        if (esp_sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED) return;
        instance()._timeValid = true;
        if (instance()._onNtpSync) instance()._onNtpSync();
    }

#elif defined(ARDUINO_ARCH_ESP8266)
    /**
     * @brief Time-set callback registered via settimeofday_cb(bool).
     *
     * settimeofday_cb() fires on ANY wall-clock set — an SNTP update or a manual
     * settimeofday()/RTC restore. The bool overload distinguishes the source, so
     * onNtpSync is invoked only for SNTP-sourced updates.
     *
     * @param fromSntp true if the time was set by the SNTP client.
     */
    static void _ntpSyncCallback(bool fromSntp) {
        if (!fromSntp) return;
        instance()._timeValid = true;
        if (instance()._onNtpSync) instance()._onNtpSync();
    }
#endif

#if defined(ARDUINO_ARCH_AVR)
    // -------------------------------------------------------------------------
    // AVR minimal SNTP client
    //
    // AVR has no SDK SNTP stack, so NetworkManager runs its own tiny client over
    // EthernetUDP, driven from update() on the loop task. It uses one server
    // (profile index 0) and opens the UDP socket only for the duration of a
    // sync, closing it afterwards so it never permanently occupies one of the
    // W5100/W5500's few hardware sockets. The request-build and reply-parse
    // halves are pure logic and are host-tested.
    // -------------------------------------------------------------------------

    /** @brief Builds a 48-byte client-mode SNTP request. */
    static void _ntpBuildRequest(uint8_t b[48]) {
        memset(b, 0, 48);
        b[0]  = 0xE3;   // LI=3 (clock unsynchronised), VN=4, Mode=3 (client)
        b[1]  = 0x00;   // Stratum (unspecified)
        b[2]  = 0x06;   // Polling interval
        b[3]  = 0xEC;   // Peer clock precision
        b[12] = 0x31; b[13] = 0x4E; b[14] = 0x31; b[15] = 0x34;  // Reference ID
    }

    /**
     * @brief Extracts the Unix epoch from a 48-byte SNTP reply.
     *
     * The transmit timestamp (seconds since 1900) is at bytes 40..43, big-endian.
     *
     * @return Seconds since 1970, or 0 for a pre-1970 / invalid timestamp.
     */
    static uint32_t _ntpParseEpoch(const uint8_t b[48]) {
        uint32_t secs1900 = ((uint32_t)b[40] << 24) | ((uint32_t)b[41] << 16)
                          | ((uint32_t)b[42] << 8)  |  (uint32_t)b[43];
        const uint32_t SEVENTY_YEARS = 2208988800UL;   // 1900 -> 1970 offset
        if (secs1900 < SEVENTY_YEARS) return 0;
        return secs1900 - SEVENTY_YEARS;
    }

    /**
     * @brief Resolves the first configured server into _avrNtpServerIp
     *        (literal IP or DNS lookup).
     *
     * DNS resolution via the Ethernet stack is blocking, so the result is cached
     * (_avrNtpServerKnown) and only re-resolved when the active adapter changes.
     *
     * @return true on success.
     */
    bool _avrNtpResolveServer() {
        char host[Host::MAX_FQDN_SIZE];
        // Same fallback as getNtp(): the serving interface's profile, or the
        // primary's when nothing is connected. Only reached while connected in
        // practice, but the two should not answer differently.
        int8_t idx = _getConnectedIndex();
        if (idx < 0) idx = 0;
        _ntpServerAtFor(idx, 0, host, Host::MAX_FQDN_SIZE);
        if (host[0] == '\0') return false;

        // Literal IP: resolve locally, without ever touching DNSClient. This
        // guarantees a literal-IP NTP server never blocks update()/loop() — the
        // recommended AVR configuration — independent of the DNS library.
        uint8_t oct[4];
        if (Host::parseIp(host, oct)) {
            _avrNtpServerIp    = IPAddress(oct[0], oct[1], oct[2], oct[3]);
            _avrNtpServerKnown = true;
            return true;
        }

        // FQDN: a real DNS lookup. DNSClient::getHostByName() is BLOCKING, so
        // update() (hence loop()) stalls for the query round-trip — or the DNS
        // library's timeout if the server is unreachable — on the first sync
        // after each connect. The result is cached until the adapter changes.
        DNSClient dns;
        dns.begin(Ethernet.dnsServerIP());
        IPAddress ip;
        if (dns.getHostByName(host, ip) == 1) {
            _avrNtpServerIp    = ip;
            _avrNtpServerKnown = true;
            return true;
        }
        return false;
    }

    /**
     * @brief Advances the post-resolution retry backoff (base, then doubling to
     *        the cap). Only used for failures *after* the server address is
     *        known, so a blocking DNS resolve is never fast-retried; a
     *        successful sync resets it to 0. Mirrors lwIP's SNTP backoff on ESP.
     */
    void _avrNtpBackoff() {
        uint32_t next = _avrNtpRetryInterval
                      ? (_avrNtpRetryInterval << 1)
                      : (uint32_t)NETWORK_MANAGER_DEFAULT_NTP_RETRY_INTERVAL;
        if (next > (uint32_t)NETWORK_MANAGER_DEFAULT_NTP_RETRY_MAX)
            next = (uint32_t)NETWORK_MANAGER_DEFAULT_NTP_RETRY_MAX;
        _avrNtpRetryInterval = next;
    }

    /** @brief Non-blocking SNTP client state machine; call once per update(). */
    void _avrNtpPoll() {
        if (!_avrNtpOn) return;                 // NTP not configured

        // Link-driven gating: on W5500 the adapter leaves CONNECTED as soon as
        // linkStatus() reports LinkOFF, so _getConnectedIndex() < 0 means "no
        // live link" within one update() tick — far faster than the manager's
        // 60 s DISCONNECTED event. While there is no link, pause and arm a fresh
        // sync (re-resolve, reset backoff) so it fires immediately once the link
        // returns. W5100 has no link detection, so this branch never triggers
        // there and the client keeps trying — an accepted W5100 compromise.
        if (_getConnectedIndex() < 0) {
            if (_avrNtpState == AvrNtpState::WAIT_REPLY) _avrNtpUdp.stop();
            _avrNtpState         = AvrNtpState::IDLE;
            _avrNtpServerKnown   = false;   // re-resolve on the restored network
            _avrNtpRetryInterval = 0;       // fresh backoff after the outage
            _avrNtpLastSyncMs    = 0;       // 0 -> due immediately
            _avrNtpDue           = true;    // fire as soon as the link is back
            return;
        }

        const uint32_t now = millis();

        // Interval check: schedule a fresh sync once the due delay has elapsed
        // since the last attempt. Normally that is the full sync interval; while
        // in post-resolution retry backoff it is the (shorter) retry delay. The
        // first sync after connect is already armed by _configureNtp.
        const uint32_t dueAfter =
            _avrNtpRetryInterval ? _avrNtpRetryInterval : _ntpSyncInterval;
        if (!_avrNtpDue && _avrNtpState == AvrNtpState::IDLE &&
            _avrNtpLastSyncMs != 0 &&
            (now - _avrNtpLastSyncMs) >= dueAfter) {
            _avrNtpDue = true;
        }

        switch (_avrNtpState) {
            case AvrNtpState::IDLE: {
                if (!_avrNtpDue) return;

                if (!_avrNtpServerKnown && !_avrNtpResolveServer()) {
                    // Resolution failed. NOT a backoff case: AVR DNS is blocking,
                    // so wait the full sync interval before re-resolving
                    // (_avrNtpRetryInterval stays 0) rather than fast-retrying.
                    _avrNtpDue        = false;
                    _avrNtpLastSyncMs = now;
                    return;
                }

                uint8_t pkt[48];
                _ntpBuildRequest(pkt);
                if (!_avrNtpUdp.begin(AVR_NTP_LOCAL_PORT)) {
                    _avrNtpBackoff();           // post-resolve failure
                    _avrNtpDue        = false;
                    _avrNtpLastSyncMs = now;
                    return;
                }
                _avrNtpUdp.beginPacket(_avrNtpServerIp, AVR_NTP_SERVER_PORT);
                _avrNtpUdp.write(pkt, 48);
                _avrNtpUdp.endPacket();
                _avrNtpReqSentMs = now;
                _avrNtpState     = AvrNtpState::WAIT_REPLY;
                return;
            }

            case AvrNtpState::WAIT_REPLY: {
                if (_avrNtpUdp.parsePacket() >= 48) {
                    // Accept only a reply from the exact address we queried.
                    // The server FQDN is resolved to one IP at send time, so
                    // this is a plain source match, not a reverse-DNS check
                    // (pool addresses don't reverse-map to the pool name). A
                    // packet from any other source is discarded while we keep
                    // waiting for the real reply until the timeout — a stray or
                    // spoofed datagram can neither be accepted nor consume the
                    // sync attempt.
                    if (_avrNtpUdp.remoteIP() != _avrNtpServerIp ||
                        _avrNtpUdp.remotePort() != AVR_NTP_SERVER_PORT) return;

                    uint8_t pkt[48];
                    _avrNtpUdp.read(pkt, 48);
                    const uint32_t epoch = _ntpParseEpoch(pkt);
                    _avrNtpUdp.stop();           // release the socket between syncs
                    _avrNtpState = AvrNtpState::IDLE;
                    _avrNtpDue   = false;
                    if (epoch != 0) {
                        _syncEpoch           = epoch;
                        _syncMillis          = millis();
                        _avrNtpLastSyncMs    = _syncMillis;
                        _avrNtpRetryInterval = 0;        // success -> back to full interval
                        _timeValid           = true;
                        if (_onNtpSync) _onNtpSync();
                    } else {
                        _avrNtpBackoff();                // got a reply but bad stamp
                        _avrNtpLastSyncMs = millis();
                    }
                    return;
                }
                if ((now - _avrNtpReqSentMs) >= AVR_NTP_REPLY_TIMEOUT_MS) {
                    _avrNtpUdp.stop();
                    _avrNtpBackoff();                   // no reply in time
                    _avrNtpState      = AvrNtpState::IDLE;
                    _avrNtpDue        = false;
                    _avrNtpLastSyncMs = now;
                }
                return;
            }
        }
    }
#endif
#endif
};

/**
 * @brief Global accessor for the NetworkManagerClass singleton.
 *
 * Use directly in sketches:
 * @code
 * NetworkManager.addAdapter(ethAdapter);
 * NetworkManager.onNtpSync([]() { Serial.println("Time synced"); });
 * NetworkManager.begin();
 * @endcode
 *
 * A reference rather than a macro, because on ESP32 the core has a class of
 * this name too (libraries/Network, whose global instance is Network). A macro
 * rewrote every later occurrence of the word, including that class's own
 * declaration, so whether a sketch compiled came down to which header it
 * happened to include first. A reference coexists: a qualified name like
 * NetworkManager::setHostname() is looked up among types and namespaces only,
 * where the core's class is still found, while a plain NetworkManager.begin()
 * finds this reference. The include of <Network.h> at the top of this file
 * makes sure the class is declared before the name is taken.
 *
 * `static` gives it internal linkage: one reference per translation unit, all
 * bound to the same singleton, and no definition needed in a .cpp — which keeps
 * the library header-only under C++11 as well as C++17. Unlike the macro it
 * replaces, this constructs the instance during static initialisation rather
 * than on first use; the constructor is defaulted and touches no other global,
 * so there is no initialisation-order hazard.
 *
 * One case is left over: naming the core's class as a plain type in a
 * declaration, `NetworkManager *p`, finds this reference instead and fails.
 * Write `class NetworkManager *p`, or define NETWORK_MANAGER_NO_GLOBAL before
 * including this header and reach the singleton through
 * NetworkManagerClass::instance() — the same escape EEPROMPreferences offers
 * for its own Preferences alias.
 *
 * That escape is deliberately not ESP32-only, though the collision that
 * prompted it is. A name this convenient can just as easily be wanted by
 * another library or by the sketch itself, on any platform. The consequence
 * for this library is that its own code must reach the singleton through
 * instance() rather than through the global it offers sketches — see
 * NetworkManagerNtpSyncHook.h, which is compiled only on ESP8266 and would
 * otherwise have depended on a name the application is free to take back.
 */
#ifndef NETWORK_MANAGER_NO_GLOBAL
static NetworkManagerClass& NetworkManager = NetworkManagerClass::instance();
#endif

// ESP8266 SNTP poll-interval control lives in the separate, opt-in header
// NetworkManagerNtpSyncHook.h (include it in exactly one translation unit to
// let setNtpSyncInterval()/NETWORK_MANAGER_DEFAULT_NTP_SYNC_INTERVAL drive the
// cadence). See the note on setNtpSyncInterval(). This indirection is an
// ESP8266/lwip2 SDK quirk; ESP32 and AVR need nothing extra.

// Setting NTP poll-interval is always available on ESP32 and AVR
#if NTP_PROFILE_ENABLED
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_AVR)
#define NETWORK_MANAGER_NTP_SYNC_INTERVAL_SETTER 1
#endif
#endif
