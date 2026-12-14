/*
 * Header-only: the Arduino IDE compiles libraries separately from the sketch, so
 * a precompiled unit would not see the configuration macros you define — being
 * header-only, the library is compiled with each includer's macros instead.
 * In a multi-file project, define those macros globally so every translation
 * unit agrees (see the README, "Where to define these").
 */

#pragma once

#if defined(ARDUINO_ARCH_ESP8266)

#include "NetworkAdapter.h"
#include "WiFiProfile.h"
#include <ESP8266WiFi.h>
#include <lwip/netif.h>   // netif_set_default() — re-point the default route
extern "C" {
#include <user_interface.h>   // wifi_set_macaddr(): the core has no setter
}

#ifndef ESP8266_WIFI_ADAPTER_DHCP_TIMEOUT
#define ESP8266_WIFI_ADAPTER_DHCP_TIMEOUT 15000
#endif

/**
 * The radio's sleep mode while connected: WIFI_NONE_SLEEP (the default),
 * WIFI_MODEM_SLEEP (the core's own default) or WIFI_LIGHT_SLEEP.
 *
 * Not the core's default, because modem sleep makes reachability the access
 * point's business: the radio is off between beacons, and frames for the device
 * wait at the AP for the next DTIM. With some APs that works; with others the
 * device associates, holds its address and is all but unreachable. Measured on
 * NodeMCUs a metre and a half from the AP, at -45 to -61 dBm: DHCP answers that
 * missed the 15 s window, so the adapter dropped the link every 11 s after
 * association; a page that took a minute to arrive, and /common.js cut off
 * after 899 bytes; NTP taking 80 s; an MQTT session the broker dropped every
 * two minutes for silence. The same firmware had run for weeks on the same AP,
 * and a newer module on the same board was unaffected. With sleep off,
 * everything came back at once.
 *
 * A device that answers requests — a web page, an MQTT subscription — wants the
 * radio listening. The cost is about 70 mA more, which a mains-powered device
 * does not notice; a battery-powered one sets WIFI_MODEM_SLEEP or
 * WIFI_LIGHT_SLEEP and accepts what its AP does with it.
 */
#ifndef ESP8266_WIFI_ADAPTER_SLEEP
#define ESP8266_WIFI_ADAPTER_SLEEP WIFI_NONE_SLEEP
#endif

/**
 * @brief NetworkAdapter implementation for ESP8266 WiFi (STA mode).
 *
 * Event-driven — uses WiFi.onStationModeGotIP() and related callbacks
 * internally. The update() method is lightweight and only checks DHCP timeout.
 *
 * DHCP timeout:
 *   If no IP is obtained within ESP8266_WIFI_ADAPTER_DHCP_TIMEOUT milliseconds
 *   after start(), the adapter transitions to FAILED.
 *   Override ESP8266_WIFI_ADAPTER_DHCP_TIMEOUT in platformio.ini or before
 *   including this header (default: 15000 ms).
 *
 * @note Only one ESP8266WiFiAdapter instance may be active at a time,
 *       as the ESP8266 supports a single STA interface. start() returns
 *       false if another instance is already active.
 */
class ESP8266WiFiAdapter : public NetworkAdapter {
public:
    /** @brief DHCP acquisition timeout in milliseconds. */
    static constexpr uint32_t DHCP_TIMEOUT = ESP8266_WIFI_ADAPTER_DHCP_TIMEOUT;

    /**
     * @brief Constructs an ESP8266WiFiAdapter with an associated WiFiProfile.
     * @param profile Reference to the WiFiProfile describing this interface.
     */
    explicit ESP8266WiFiAdapter(WiFiProfile& profile)
        : NetworkAdapter(profile)
        , _wifiProfile(profile)
        , _connectingStart(0)
    {}

    // -------------------------------------------------------------------------
    // NetworkAdapter interface
    // -------------------------------------------------------------------------

    /**
     * @brief Starts the WiFi connection in STA mode.
     *
     * Reads SSID, password, hostname and TX power from the profile.
     * Registers internal event callbacks if not already registered.
     * Transitions to CONNECTING.
     *
     * @return true if SSID is non-empty and WiFi.begin() was called,
     *         false if the profile has no SSID or another instance is active.
     */
    bool start() override {
        if (_activeCount > 0) return false;

        // Profile must have a valid SSID
        char ssid[WiFiProfile::MAX_SSID_SIZE];
        if (!_wifiProfile.getSsid(ssid, sizeof(ssid))) return false;
        if (ssid[0] == '\0') return false;

        // Register event callbacks once
        if (!_eventRegistered) {
            _gotIpHandler = WiFi.onStationModeGotIP(_onGotIp);
            _disconnectedHandler = WiFi.onStationModeDisconnected(_onDisconnected);
            _eventRegistered = true;
        }

        // NetworkManager is the sole authority on retry/fallback timing —
        // disable the ESP8266 core's own reconnect so it cannot race with
        // our state machine (mirrors the ESP32 adapter's approach).
        WiFi.setAutoReconnect(false);

        // mode(WIFI_STA) first, so the calls below act on an existing
        // station netif rather than on nothing. TX power is the one that has to
        // wait for begin() — see there.
        WiFi.mode(WIFI_STA);
        // Before begin(), so the association already runs with it, and on every
        // start(): the core applies it to the running radio only.
        WiFi.setSleepMode(ESP8266_WIFI_ADAPTER_SLEEP);

        // The station address, brought to the profile's before anything is
        // sent, and written only when it differs: the radio is left alone
        // unless an override is set (or was just removed). Refusing to start
        // on failure keeps the status from naming an address the radio does
        // not use.
        if (!_syncMac()) return false;

        // Hostname before the DHCP request, so the lease carries it.
        //
        // With core debug on you may see
        //   WiFi.hostname(...): lwIP error -12 on interface st
        // on a reconnect. It is harmless: the core assigns the name to every
        // netif unconditionally and only *then* tries dhcp_renew() to refresh an
        // existing lease straight away, which fails on an interface that has
        // just gone down. The name itself is set, and the next DHCP request
        // carries it.
        char hostname[NetworkProfile::MAX_HOSTNAME_SIZE];
        _wifiProfile.getHostname(hostname, sizeof(hostname));
        WiFi.hostname(hostname);

        // Apply static IP if DHCP disabled.
        // Note: WiFiProfile::getConfig() only overloads WiFiConfig, not the
        // base NetworkConfig — it must be used here even though only the
        // base (IP/DHCP) fields are read.
        WiFiProfile::WiFiConfig cfg;
        _wifiProfile.getConfig(cfg);
        if (!cfg.dhcp) {
            WiFi.config(cfg.ip, cfg.gateway, cfg.mask, cfg.dns[0]);
        }

        // Start STA

        char password[WiFiProfile::MAX_PASSWORD_SIZE];
        _wifiProfile.getPassword(password, sizeof(password));
        WiFi.begin(ssid, password[0] != '\0' ? password : nullptr);

        // TX power must be applied after begin(): setOutputPower() acts on a
        // running radio, and a value set before it is silently discarded — the
        // ESP32 adapter applies it at the same point for the same reason.
        // Re-applied on every start(), so it survives reconnects.
        _applyTxPower();

        _instance        = this;
        _activeCount++;
        _connectingStart = millis();
        _setState(State::CONNECTING);
        return true;
    }

    /**
     * @brief Disconnects WiFi and transitions to IDLE.
     *
     * Calls WiFi.disconnect() and resets the DHCP timer.
     */
    void stop() override {
        // Transition to IDLE first — mirrors the ESP32 adapters. Although the
        // ESP8266 is single-threaded, _setState(IDLE) before WiFi.disconnect()
        // ensures that the _onDisconnected callback (which may fire synchronously
        // during disconnect on some core versions) sees IDLE and returns early
        // via its state guard, rather than re-transitioning to FAILED.
        _setState(State::IDLE);
        _clearStatus();
        WiFi.setAutoReconnect(false);
        if (_instance == this) _instance = nullptr;
        if (_activeCount > 0) _activeCount--;
        _connectingStart = 0;
        WiFi.disconnect();
    }

    /**
     * @brief Checks DHCP timeout.
     *
     * If the adapter is in CONNECTING state and no IP has been obtained
     * within DHCP_TIMEOUT milliseconds, transitions to FAILED.
     */
    void update() override {
        const State s = getState();
        if (s == State::CONNECTED) { _watchAddress(); return; }
        if (s != State::CONNECTING) return;
        if (millis() - _connectingStart > DHCP_TIMEOUT) {
            _setState(State::FAILED);
        }
    }

    /** @brief Returns the actual IP address of the adapter. */
    IPAddress getLocalIP() const override { return WiFi.localIP(); }

    /**
     * @brief Makes the station interface the default route (ESP8266).
     *
     * lwIP keeps a single netif_default. The wired driver marks its netif
     * LINK_UP statically and only expresses a default preference; stopping it
     * does not hand the default to the station, so after a fallback the default
     * can stay on the now-unused wired netif and WiFi has no route out. The
     * station netif is identified by its IP, independent of core netif naming.
     */
    void setDefaultRoute() override {
        IPAddress ip = WiFi.localIP();
        if ((uint32_t)ip == 0) return;
        for (netif* n = netif_list; n != nullptr; n = n->next) {
            if (ip4_addr_get_u32(ip_2_ip4(&n->ip_addr)) == (uint32_t)ip) {
                netif_set_default(n);
                return;
            }
        }
    }

    /**
     * @brief Sets the WiFi transmit power in dBm at runtime.
     *
     * Writes through to the profile (validated + lock-protected) and applies it
     * immediately *if the radio is running*; setOutputPower() has nothing to act
     * on otherwise, and the value then takes effect at the next connect, since
     * start() re-applies it after begin(). Persist it across reboots by saving
     * the profile.
     *
     * @return false if @p dBm is not accepted by the platform (nothing changed).
     */
    bool setTxPower(float dBm) {
        if (!_wifiProfile.setTxPower(dBm)) return false;   // validated + stored in the profile
        _applyTxPower();
        return true;
    }

    /** @brief Configured TX power in dBm (from the profile), or NaN for the hardware default. */
    float getTxPower() const { return _wifiProfile.getTxPower(); }

    /** @brief Current RSSI in dBm (only meaningful while connected). */
    int getRssi() const { return WiFi.RSSI(); }

    /**
     * @brief Live link details: SSID, signal strength, the AP's BSSID and the
     *        channel.
     *
     * Read from the radio, not from the profile: what the device is actually
     * associated with can differ from what was configured, and that difference
     * is the point of a status page.
     */
    bool getLinkInfo(LinkInfo& out) const override {
        if (WiFi.status() != WL_CONNECTED) return false;
        snprintf(out.ssid, sizeof(out.ssid), "%s", WiFi.SSID().c_str());
        out.hasSsid = out.ssid[0] != '\0';
        out.rssi    = (int8_t)WiFi.RSSI();
        out.hasRssi = true;
        const uint8_t* b = WiFi.BSSID();
        if (b) { memcpy(out.bssid, b, sizeof(out.bssid)); out.hasBssid = true; }
        // The channel says the band too (above 14 is 5 GHz), so a dual-band
        // radio's choice shows without a field of its own.
        const int ch = WiFi.channel();
        if (ch > 0) { out.channel = (uint8_t)ch; out.hasChannel = true; }
        return out.hasSsid || out.hasRssi || out.hasBssid || out.hasChannel;
    }

private:
    WiFiProfile& _wifiProfile;     ///< Typed reference to the WiFi profile.
    uint32_t     _connectingStart; ///< millis() timestamp when CONNECTING began.
    /** @brief Applies the profile's TX power to the radio (no-op when NaN). */
    void _applyTxPower() {
        const float dBm = _wifiProfile.getTxPower();
        if (isnan(dBm)) return;
        WiFi.setOutputPower(dBm);
    }

    static ESP8266WiFiAdapter* _instance;      ///< Active adapter instance (singleton).
    static uint8_t             _activeCount;   ///< Number of active instances (max 1).
    static bool                _eventRegistered; ///< true if callbacks were registered.

    // Event callback handles — needed for unregistering on stop()
    static WiFiEventHandler _gotIpHandler;
    static WiFiEventHandler _disconnectedHandler;

    /// An ADDRESS drop already counted; cleared when an address arrives.
    bool     _addressLostNoted = false;
    /// millis() when the address was first seen gone, 0 while there is one.
    uint32_t _addressGoneSince = 0;

    /// How long the address must stay gone before it counts — see below.
    static constexpr uint32_t ADDRESS_LOSS_SETTLE_MS = 2000;

    /**
     * @brief Counts an address lost while the station stays associated.
     *
     * The ESP8266 core has no lost-IP event — the ESP32's STA_LOST_IP has no
     * counterpart — so the loss is seen by polling. Counted once per loss, and
     * only counted: the adapter stays CONNECTED as it always has here, because
     * the counters are diagnostics and must not change what the manager does.
     * When the lease comes back, the core's GOT_IP refreshes the snapshot.
     *
     * A disassociation clears the address too, and the core's disconnect
     * event need not arrive in the same pass of the loop; the address must
     * therefore stay gone for ADDRESS_LOSS_SETTLE_MS first. A link drop moves
     * the adapter off CONNECTED within that time and is counted as LINK alone.
     */
    void _watchAddress() {
        if ((uint32_t)WiFi.localIP() != 0) {
            _addressLostNoted = false;
            _addressGoneSince = 0;
            return;
        }
        if (_addressLostNoted) return;
        const uint32_t now = millis();
        if (_addressGoneSince == 0) { _addressGoneSince = now ? now : 1; return; }
        if (now - _addressGoneSince < ADDRESS_LOSS_SETTLE_MS) return;
        _addressLostNoted = true;
        _noteDrop(DropKind::ADDRESS);
    }

    /**
     * @brief Called when the station obtains an IP address.
     * @param event Event data containing the assigned IP.
     */
    static void _onGotIp(const WiFiEventStationModeGotIP& /*event*/) {
        if (!_instance) return;
        _instance->_connectingStart = 0;
        _instance->_addressLostNoted = false;
        _instance->_addressGoneSince = 0;
        // Capture the live snapshot before the CONNECTED event is delivered, so
        // an app event handler that reads getStatus() already sees valid data.
        _instance->_cacheStatus(_instance->_buildStatus());
        _instance->_setState(State::CONNECTED);
    }

    /**
     * @brief Called when the station disconnects.
     *
     * Only transitions to FAILED when the adapter is currently CONNECTED
     * or CONNECTING — this event also fires as a side effect of our own
     * stop() (WiFi.disconnect()), at which point the adapter is already
     * IDLE and the event must be ignored. Without this check, stop()
     * followed by this callback would immediately re-mark a deliberately
     * stopped adapter as FAILED, which NetworkManager would then try to
     * restart. Mirrors the equivalent check in ESP32WiFiAdapter.
     *
     * @param event Event data containing the disconnect reason.
     */
    static void _onDisconnected(const WiFiEventStationModeDisconnected& event) {
        if (!_instance) return;
        if (_instance->getState() == State::CONNECTED ||
            _instance->getState() == State::CONNECTING) {
            _instance->_noteDrop(DropKind::LINK, (uint16_t)event.reason);
            _instance->_clearStatus();
            _instance->_setState(State::FAILED);
        }
    }

    /**
     * @brief Brings the station MAC to the profile's.
     *
     * The SDK keeps the station address and gives it to the netif when the
     * station connects, so setting it between mode() and begin() covers both.
     *
     * @return true if the station now uses the profile's address.
     */
    bool _syncMac() {
        uint8_t want[NetworkProfile::MAC_LEN];
        uint8_t have[NetworkProfile::MAC_LEN];
        if (!_wifiProfile.getMac(want)) return false;
        WiFi.macAddress(have);
        if (memcmp(have, want, sizeof(have)) == 0) return true;
        return wifi_set_macaddr(STATION_IF, want);
    }

    /** @brief Builds a live status snapshot from the WiFi interface. */
    NetworkStatus _buildStatus() const {
        NetworkStatus s;
        s.interfaceType = getProfile().getInterfaceType();
        // Beside interfaceType because it is the same kind of fact: what this
        // interface is, not what its link is doing. From the profile here, as
        // every adapter in this library owns its MAC that way — start() made
        // the radio's address match it, so the two cannot disagree.
        getProfile().getMac(s.mac);
        s.connected     = true;
        s.localIP       = WiFi.localIP();
        s.subnetMask    = WiFi.subnetMask();
        s.gateway       = WiFi.gatewayIP();
        for (uint8_t i = 0; i < NetworkProfile::DNS_SERVER_COUNT; i++) {
            s.dns[i] = WiFi.dnsIP(i);
        }
        return s;
    }
};

// -----------------------------------------------------------------------------
// Static member definitions
//
// inline (C++17): these are definitions, so without it every translation unit
// that includes this header emits its own and the link fails with "multiple
// definition of". A single-file Arduino sketch never hits that — everything
// lands in one unit — and even a multi-file project usually includes an adapter
// from just one .cpp, which is why this went unnoticed. It was a limit nobody
// chose and nobody wrote down: where such a constraint is real this library
// says so, as NetworkManagerNtpSyncHook.h does ("exactly one translation
// unit"), so silence here read as "include it wherever you like".
//
// (The multi-file note at the top of this file is about something else: making
// the configuration macros visible to every unit alike. It does not ask anyone
// to include this header twice.)
//
// inline keeps the header-only layout the Arduino IDE's build order requires
// while letting the linker fold the definitions into one object.
// -----------------------------------------------------------------------------

inline ESP8266WiFiAdapter* ESP8266WiFiAdapter::_instance         = nullptr;
inline uint8_t             ESP8266WiFiAdapter::_activeCount      = 0;
inline bool                ESP8266WiFiAdapter::_eventRegistered  = false;
inline WiFiEventHandler    ESP8266WiFiAdapter::_gotIpHandler;
inline WiFiEventHandler    ESP8266WiFiAdapter::_disconnectedHandler;

#endif // ARDUINO_ARCH_ESP8266
