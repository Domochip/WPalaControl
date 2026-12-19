![GitHub Release](https://img.shields.io/github/v/release/Domochip/WPalaControl)
![Home Assistant](https://img.shields.io/badge/home_assistant-2024.11+-blue.svg?logo=homeassistant)

# WPalaControl

**WPalaControl** is a Wi-Fi adapter (based on a D1 Mini) to control and monitor stoves using a **Fumis controller** (Palazzetti, Jotul, Godin, ...).

- 🔥 Power on/off, set point, power level, fans, silent mode, chrono programs, parameters
- 📊 Status, alarms, temperatures, counters, pellet consumption, delta pressure
- 🗓️ WPalaControl chrono: weekly schedule run by the module (up to 8 programs with temperature, power and fans, up to 8 slots per day), as an alternative to the stove chrono
- ⏲️ Timer: switches the stove on or off once, after a delay or at a time of day
- 🖥️ Web interface: stove console (live), Timer and weekly Chrono editor
- 🔌 Native HTTP API compatible with existing Palazzetti/Fumis apps and plugins
- 📡 MQTT with Home Assistant auto-discovery
- ⬆️ Online firmware update from GitHub (also as a Home Assistant Update entity)
- 🕒 Optional stove clock synchronization (NTP)
- 💾 Configuration backup and restore
- 🔒 Optional password protection of the web interface

## Contents

- [WPalaControl](#wpalacontrol)
  - [Contents](#contents)
  - [Quick start](#quick-start)
  - [Stove compatibility](#stove-compatibility)
  - [Home Automation compatibility](#home-automation-compatibility)
  - [Get your adapter](#get-your-adapter)
  - [Connect it to the stove](#connect-it-to-the-stove)
  - [First boot](#first-boot)
  - [Web interface](#web-interface)
    - [Overview](#overview)
    - [Chrono](#chrono)
      - [WPalaControl chrono](#wpalacontrol-chrono)
      - [Stove chrono](#stove-chrono)
    - [Settings](#settings)
      - [WiFi](#wifi)
      - [System](#system)
      - [Stove](#stove)
      - [Home Automation](#home-automation)
      - [Backup \& Restore](#backup--restore)
      - [Maintenance](#maintenance)
    - [Firmware](#firmware)
  - [Use it](#use-it)
    - [HTTP](#http)
    - [MQTT](#mqtt)
  - [Command list](#command-list)
  - [Published MQTT values](#published-mqtt-values)
  - [Troubleshooting](#troubleshooting)
  - [Recovery Mode](#recovery-mode)

## Quick start

1. Check that your stove has a [Fumis controller](#stove-compatibility)
2. Plug the module into the stove with the provided cable (or the [right one](#connect-it-to-the-stove) if you built it yourself)
3. Connect to the `WPalaControl` Wi-Fi network (password: `password`)
4. In **Settings**, enter your Wi-Fi credentials and click **Save & apply**
5. Open <http://wpalacontrol.local>, then configure MQTT / Home Assistant if needed

## Stove compatibility

WPalaControl works with stoves using the **Fumis controller**, used by many manufacturers:

Palazzetti / Jotul / TurboFonte / Godin / Fonte Flamme / Invicta / Casatelli / Alpis / Faizen / HETA / ...

To check if your stove is compatible, look for one of these control panels or motherboards:

<img src="img/fumis2.png" alt="Fumis control panel" height="165"> <img src="img/fumis-premium.png" alt="Fumis Premium touchscreen control panel" height="165"> <img src="img/fumis-premium-xl.png" alt="Fumis Premium XL touchscreen control panel" height="165"> <img src="img/fumis.png" alt="Fumis motherboard" height="165">

## Home Automation compatibility

| | Integration | Preview |
| --- | --- | --- |
| <img src="https://www.home-assistant.io/images/home-assistant-logo-vertical.svg" alt="Logo Home Assistant" height="128"> | [MQTT Integration](https://www.home-assistant.io/integrations/mqtt/) (auto-discovery)<br>Most options and fan controls | ![Home Assistant MQTT card](img/hacard.png) |
| <img src="https://www.home-assistant.io/images/home-assistant-logo-vertical.svg" alt="Logo Home Assistant" height="128"> | [Palazzetti Integration](https://www.home-assistant.io/integrations/palazzetti)<br>(Home Assistant 2024.11 minimum)<br>Basic implementation for now | ![Home Assistant Palazzetti card](img/hacard-pala-integ.png) |
| <img src="https://raw.githubusercontent.com/jeedom/core/master/core/img/logo-jeedom-petit-nom-couleur-256x256.png" alt="Logo Jeedom" height="128"> | [Palazzetti plugin](https://www.jeedom.com/market/index.php?v=d&p=market_display&id=3104) | ![Jeedom widget](https://domotechdiscord.github.io/Docs/Palazzetti/images/widget_1.png) |

## Get your adapter

![Complete module](img/complete-module.jpg)

- 🛍️ **Ready to use**: I produce small batches, available here:
  [![Lectronz product](img/lectronz-medium.png)](https://lectronz.com/products/wpalacontrol)
- 🔧 **Build it yourself**: schematic, PCB, box and firmware are described in [BUILD](BUILD.md)

## Connect it to the stove

- ✅ If your stove has an accessible RJ12 connector, simply plug the cable in.
- 🔍 If not, you need an additional cable and a splitter: see [Splitter Cabling](SPLITTERCABLING.md).

If you bought your WPalaControl ready to use, the right cable is provided: simply use it.

> [!WARNING]
> If you built it yourself (or use another cable), use the correct cable for your hardware version (written on the PCB):
>
> - Hardware **V1.x**: **crossed** cable
> - Hardware **V2.x**: **straight** cable

![WPalaControl RJ12 pinout](img/rj11-pinout.png)

## First boot

On first boot, the module creates its own Wi-Fi network (AP mode):

| Firmware | SSID | Password |
| --- | --- | --- |
| 3.2.0 and higher | `WPalaControl` | `password` |
| 3.1.x and lower | `WirelessPalaControlXXXX` | `PasswordPalaControl` |

You should be redirected to the module page automatically. If not, go to <http://192.168.4.1>.

Once the module is connected to your Wi-Fi network, it is reachable at 👉 <http://wpalacontrol.local> 👈

> [!NOTE]
> The access point is only started when the module is not connected to your Wi-Fi network (first boot, wrong settings, network down).

## Web interface

The web interface has four pages (**Overview**, **Chrono**, **Settings** and **Firmware**) and works on phones. It follows the light or dark theme of your device; the button at the top right switches it.

### Overview

![Overview page](img/overview.png)

1. **Live**: values update by themselves. When a newer page takes the live updates, this one shows **Paused**: click **Resume** to get them back
2. **Chrono**: the chrono controlling the stove (Stove chrono or WPalaControl chrono), whether it is on, and the running or next program (click to open the [Chrono](#chrono) page). When a Timer is set, a second pill shows when it switches the stove
3. **What the stove is doing**: state with its status name and code, and the cycle (Off, Ignition, Burning, Stopping)
4. **Power button**: click to switch on, **hold 1 second** to switch off. During an alarm, hold it to reset the alarm (this also switches the stove off)
5. **Timer**: switches the stove on or off once, after a delay (15 minutes to 24 hours) or at a time of day. It is run by the module, so it works with or without a chrono. If you switch the stove on yourself (web page, Home Assistant, HTTP API) while a Timer is set to switch it on, the Timer is cancelled, and the same goes for off. A reboot of the module (power cut, firmware update) also cancels it
6. **Today's programs** of the chrono in use, with its time (shown when the chrono is on, click to open the Chrono page). A set Timer is marked on the bar
7. **Temperature**: set the target with **−** / **+** or drag it along the scale (sent when you release it). The arrow is the current temperature. Steps are 0.2 °C with the [0.2° setpoint step](#stove) option, 1 °C otherwise
8. **Heating power** (1 to 5) and **fans** of your stove (Room fan, Fan 3, Fan 4). Hydro stoves also show their water temperatures here
9. **Readings**: combustion and usage values. **Other values** lists everything else the stove returned
10. **Home Automation**: MQTT connection state and result of the last publish

Stove values refresh every "Upload Period" (even when Home Automation is disabled), and changes made elsewhere (another page, Home Assistant, HTTP API, the chrono or the Timer) show up right away. When the stove doesn't answer, an alert says so and the last values stay shown, greyed out.

Below, the **Device** cards show the module **System** (firmware, serial number, uptime, local time with its NTP state, free heap, logged crashes with Download and Clear buttons) and **Network** (connection, signal, IP address, MAC, access point).

### Chrono

Two chronos can control the stove. Choose one at the top of the page:

- **Stove chrono**: runs on the stove itself: 6 programs, up to 3 per day, temperature only. It works without WPalaControl
- **WPalaControl chrono**: runs on the module: up to 8 programs (temperature, and optionally heating power and fans), up to 8 slots per day, times to the minute

Only one chrono controls the stove. Choosing the WPalaControl chrono switches the stove chrono off (nothing is saved if the stove doesn't answer). Switching the stove chrono on again, from this page, the stove panel, the Palazzetti app or Home Assistant, makes it the one used.

For both chronos (numbers 1 and 2 on both screenshots below):

1. **Chrono enabled**: turns the weekly schedule on or off
2. **Clock**: the stove chrono runs on the **Stove clock**, the WPalaControl chrono on the **WPalaControl time**. **Time source** tells where the WPalaControl time comes from:
   - **Network time** (NTP)
   - **WPalaControl clock**: the time server hasn't answered for a while, the module keeps the time with its own clock
   - **Stove clock**: the module restarted without a time server, it takes the time from the stove clock

   **Sync stove time** sets the stove clock from the module time; **Auto sync** shows whether the module keeps it on time, with a link to the option in [Settings](#stove)

Changes are sent with **Save & apply** (or dropped with **Discard**), including the choice of chrono and **Chrono enabled**. When the chrono is off, the schedule can still be edited and saved: it is used as soon as the chrono is turned on.

#### WPalaControl chrono

![Chrono page: WPalaControl chrono](img/chrono.png)

3. **Programs**: name, temperature, heating power and fans (Room fan, and Fan 3 / Fan 4 if your stove has them). A setting set to **Keep** is left as it is on the stove. **Used** counts the slots using the program; a change to a program applies to all of them
4. **Week**: up to 8 slots per day, each using a program. Click an empty spot or **+** to add a slot, click a slot to edit it, drag it or its ends (5-minute steps)
5. **Copy Monday to weekdays**
6. **Behaviour**:
   - **Between slots**: at the end of a slot with no slot right after it, switch the stove off, or leave it as it is
   - **Manual changes during a slot** (switching the stove off by hand, changing the temperature, power or fans): kept until the next slot, or the slot settings applied again every hour

At the start of each slot, the WPalaControl chrono applies the program settings, then switches the stove on. It is paused while the time is unknown or the stove hasn't answered since the module started.

#### Stove chrono

![Chrono page: Stove chrono](img/chrono-stove.png)

3. **Programs**: the 6 programs of the stove. Drag the start and stop handles on the bar (5-minute steps) or type the exact times, and set the temperature with **−** / **+**
4. **Week**: up to 3 programs per day, drawn on the bar of the day
5. **Copy Monday to all days**

### Settings

Settings are grouped into **Device**, **Application** and **Maintenance** (list on the left on wide screens). Changed settings are kept until you click **Save & apply** in the bar at the bottom of the page (or **Discard**).

![Settings page: Device](img/settings-device.png)

#### WiFi

- **Network**: nearby networks (strongest signal first). Click one to fill in the SSID
- **SSID & Password**: credentials of your Wi-Fi network
- **Hostname**: name of the module on the network
- **Static IP**: use a fixed IP configuration instead of DHCP
  - **IP address, Netmask, Gateway, DNS 1 & 2**: fixed IP configuration (IP address is required)

Leave the SSID empty to keep the module in AP mode (reachable at <http://192.168.4.1>).

#### System

- **Timezone**: your timezone, used for the module local time (default: Europe/Paris)
- **NTP server**: time server used by the module (IP or DNS name). Leave empty to use `pool.ntp.org` (default)
- **Web password**: protects the web interface with a password (user: `admin`). Leave empty to disable authentication (default). The password is never requested from devices connected to the module's own Wi-Fi network (AP mode). The HTTP API used by home automation systems stays reachable without password for compatibility reasons (see [HTTP](#http)). After setting a new password, the page reloads and asks for it

![Settings page: Application](img/settings-application.png)

#### Stove

- **Synchronize stove clock**: keeps the stove clock on time (useful for chrono programs). The stove clock is compared with the module local time (NTP) after boot, then every hour, and set only when it drifts more than 1 minute (daylight saving time changes included). The [Chrono](#chrono) page shows the stove clock and its difference with the module time
- **0.2° setpoint step**: the setpoint is adjusted by 0.2 °C steps (using `SET+STPF`) instead of 1 °C steps (using `SET+SETP`), on the [Overview](#overview) page and in Home Assistant. Only shown if the stove supports it (air stoves)

#### Home Automation

- **Protocol**: enable/disable MQTT communication
- **Broker, Port, Username, Password**: MQTT broker details (username and password are optional)
- **Base topic**: prefix of all WPalaControl topics (placeholders: `$sn$`, `$mac$`, `$model$`)
- **Upload period**: refresh interval of stove information (15 to 300 seconds)
- **MQTT type**: defines MQTT topics and data structure:
  - **Generic**: raw values under the base topic (e.g. `{baseTopic}/T1` = `20.00`)
  - **Generic JSON**: a JSON per category (e.g. `{baseTopic}/TMPS` = `{"INFO":{"CMD":"GET TMPS","RSP":"OK"},...}`)
  - **Generic Categorized**: raw values under a category topic (e.g. `{baseTopic}/TMPS/T1` = `20.00`)
- **Home Assistant discovery**: enable/disable Home Assistant auto-discovery (Home Assistant 2024.11 or newer). Two devices are created: **WPalaControl** (module: Wi-Fi, MQTT, firmware update, time source) and **Stove** (stove entities, chrono and Timer), each published as one discovery message (device discovery). Discovery data and states are published again when Home Assistant restarts. Chrono and Timer entities:
  - **Time source** (WPalaControl device): where the WPalaControl time comes from
  - **Current program**: program of the running slot of the WPalaControl chrono, `Between slots`, `Paused`, `Chrono off`, or `Stove chrono`
  - **Chrono**: switch of the chrono in use (stove or WPalaControl)
  - **Timer**: when the Timer switches the stove (`On at 12:30`), or `No timer`
  - **Set timer**: starts a Timer (`On in 30 min` to `Off in 8 h`) or cancels it (`No timer`). `Other` shows a Timer set to another delay from the Overview page or the HTTP API

  Timer and Set timer are only created for stoves that can be switched on and off.

> [!NOTE]
> Device discovery is used since 4.2.0 (one discovery message per entity before). When updating from an older version, the existing Home Assistant entities are moved to it automatically at the first start: they keep their entity IDs, names, settings and history.

![Settings page: Maintenance](img/settings-maintenance.png)

#### Backup & Restore

- **Backup**: downloads the configuration in a JSON file named after the module serial number, firmware version and date (e.g. `WPalaControl_1a2b3c4d_4.0.0_20261201-1015.json`). WiFi settings are not included
- **Restore**: select a backup file, check the summary of the settings that will be replaced, then confirm. The module restarts with the restored configuration; its WiFi settings are kept as they are

> [!WARNING]
> The backup contains the **Web password** (and the MQTT password): keep the file in a safe place. Restoring it also replaces the current Web password, or removes it if the backup has none.

#### Maintenance

- **Restart**: restart the module
- **Recovery Mode**: reminder of how to start the module in [Recovery Mode](#recovery-mode)
- **Reset configuration**: erase all settings (System, WiFi, Application) and restart the module with its default configuration (after a confirmation). The module then starts its own Wi-Fi network (AP mode, see [First boot](#first-boot)) and is reachable at <http://192.168.4.1>

### Firmware

![Firmware page](img/firmware.png)

- **Installed / Available**: version installed on the module and latest release published on [GitHub](https://github.com/Domochip/WPalaControl/releases), with its title, date, summary and link
  - **Check again**: check GitHub again for the latest release
  - **Update**: download and install the latest release (shown as **Up to date** when there is no newer version)
- **Manual update**: drop a firmware file downloaded from the [releases page](https://github.com/Domochip/WPalaControl/releases), or click to browse, then confirm
  - Expected file name: `WPalaControl.x.y.z.bin`
  - Older `WirelessPalaControl.*.bin` files are also accepted

> [!CAUTION]
> Do not power off the module during the update. It reboots automatically when the update is done.

- ℹ️ Online update requires Internet access from the module (not available in AP mode). If you configured a static IP, make sure Gateway and DNS are set (not needed with DHCP).
- 🏠 With MQTT and Home Assistant discovery enabled, a firmware **Update** entity is also available in Home Assistant (checked once a day).

## Use it

Commands are the same for HTTP and MQTT: see the [Command list](#command-list).

### HTTP

Send an HTTP GET request to the module:

```text
http://wpalacontrol.local/cgi-bin/sendmsg.lua?cmd={command}
```

This API never requires the **Web Password**, so existing apps and plugins keep working when it is set.

Commands changing the stove (`SET` and `CMD`) are also published (MQTT and open web pages), so Home Assistant and the web interface see the change right away.

Example: `http://wpalacontrol.local/cgi-bin/sendmsg.lua?cmd=GET+TMPS` returns:

```json
{"INFO":{"CMD":"GET TMPS","RSP":"OK"},"DATA":{"T1":20.6,"T2":21,"T3":18,"T4":0,"T5":0},"SUCCESS":true}
```

### MQTT

Once MQTT is configured, send commands to the `{baseTopic}/cmd` topic:

```bash
mosquitto_pub -h <broker> -t "WPalaControl/cmd" -m "SET+SETP+21"
```

The result is:

- published following the configured MQTT Type
- published on `{baseTopic}/result` in JSON format

Other topics published by the module:

| Topic | Content |
| --- | --- |
| `{baseTopic}/connected` | `0`: not connected / `1`: connected but no communication with the stove / `2`: module and stove connected |
| `{baseTopic}/Core` | Module status in JSON (manufacturer, model, sn, version, uptime in seconds, localtime, freeheap), refreshed every "Upload Period" |
| `{baseTopic}/WiFi` | Wi-Fi status in JSON (apmode, stationmode, stationip, bssid, rssi, ...), refreshed every "Upload Period" |
| `{baseTopic}/App` | WPalaControl status in JSON (MQTT status, last publish result, ...), refreshed every "Upload Period" |
| `{baseTopic}/update` | Latest available firmware update information |
| `{baseTopic}/update/install` | Command topic to trigger a firmware update (used by Home Assistant) |

## Command list

⏲️: Published automatically every "Upload Period" (MQTT)  
✨: WPalaControl specific command

| Command | Description | Values | Notes |
| ------- | ----------- | ------ | :---: |
| `GET+STDT` | Get static data | | |
| `GET+ALLS` | Get all status data | | |
| `GET+STAT` | Get stove status | | ⏲️ |
| `GET+TMPS` | Get stove temperatures | | ⏲️ |
| `GET+FAND` | Get fan values | | ⏲️ |
| `GET+SETP` | Get current Set Point (desired temperature) | | ⏲️ |
| `GET+POWR` | Get current power | 1-5 | ⏲️ |
| `GET+CUNT` | Get counters | | |
| `GET+CNTR` | Get counters (same as `GET+CUNT`) | | ⏲️ |
| `GET+DPRS` | Get delta pressure data | | ⏲️ |
| `GET+TIME` | Get stove clock data | | ⏲️ |
| `GET+IOPT` | Get IO ports status | | |
| `GET+SERN` | Get stove Serial Number | | |
| `GET+MDVE` | Get stove model and firmware version | | |
| `GET+CHRD` | Get chrono data | | |
| `GET+PARM+92` | Get parameter (e.g. 92 = pellet type) | parameter number | |
| `GET+HPAR+57` | Get hidden parameter (e.g. 57 = % of pellet to feed for pellet type 3) | parameter number | |
| `BKP+PARM+CSV` | Get all parameters in a CSV file (HTTP only) | | ✨ |
| `BKP+PARM+JSON` | Get all parameters in a JSON file (HTTP only) | | ✨ |
| `BKP+HPAR+CSV` | Get all hidden parameters in a CSV file (HTTP only) | | ✨ |
| `BKP+HPAR+JSON` | Get all hidden parameters in a JSON file (HTTP only) | | ✨ |
| `CMD+ON` | Turn stove ON | | |
| `CMD+OFF` | Turn stove OFF | | |
| `SET+POWR+3` | Set power | 1-5 | |
| `SET+PWRU` | Increase power by 1 unit | | |
| `SET+PWRD` | Decrease power by 1 unit | | |
| `SET+SETP+20` | Set Set Point (desired temperature) | temperature | |
| `SET+STPF+19.8` | Set Set Point with 0.2°C precision (depends on your stove model) | temperature | ✨ |
| `SET+STPU` | Increase Set Point by 1 unit | | |
| `SET+STPD` | Decrease Set Point by 1 unit | | |
| `SET+RFAN+7` | Set Room Fan value | 0-5; 6=Max; 7=Auto | |
| `SET+FN2U` | Increase Room Fan by 1 unit | | |
| `SET+FN2D` | Decrease Room Fan by 1 unit | | |
| `SET+FN3L+0` | Set Room Fan 3 value | 0-5 | |
| `SET+FN4L+0` | Set Room Fan 4 value | 0-5 | |
| `SET+SLNT+0` | Set Silent mode | 0-1 | |
| `SET+TIME+2023-12-28+19:42:00` | Set stove date and time | year 2000-2099, month 1-12, day 1-31, hour 0-23, min 0-59, sec 0-59 | |
| `SET+CSST+0` | Set Chrono status | 0-1 | |
| `SET+CSTH+2+18` | Set Chrono Program start hour | prog 1-6, hour 0-23 | |
| `SET+CSTM+2+30` | Set Chrono Program start minute | prog 1-6, min 0-59 | |
| `SET+CSPH+2+22` | Set Chrono Program stop hour | prog 1-6, hour 0-23 | |
| `SET+CSPM+2+45` | Set Chrono Program stop minute | prog 1-6, min 0-59 | |
| `SET+CSET+2+19` | Set Chrono Program Set Point | prog 1-6, temperature | |
| `SET+CDAY+7+3+6` | Set Chrono Program for a week day (Day-Mem-Prog) | day 1-7, mem 1-3, prog 1-6 | |
| `SET+CPRD+1+19+18+30+22+45` | Set Chrono Program data (Prog-Temp-StartH-StartM-StopH-StopM) | prog 1-6, temperature, 0-23, 0-59, 0-23, 0-59 | |
| `SET+PARM+92+2` | Set parameter 92 to value 2 (pellet type) | parameter number, value (e.g. 1-3 for 92) | |
| `SET+HPAR+57+95` | Set hidden parameter 57 to value 95 (% of pellet to feed for pellet type 3) | parameter number, value | |
| `WPC+ALLS` | Get the WPalaControl chrono and Timer state, and the time source | | ✨ |
| `WPC+TMRD` | Get the Timer | | ✨ |
| `WPC+TMWR+1+60` | Set the Timer: stove OFF (0) or ON (1) after that many minutes (`WPC+TMWR+0+0` cancels it) | 0-1, minutes 1-1440 | ✨ |
| `WPC+CHWR+1` | Turn the chrono in use (WPalaControl or stove) OFF (0) or ON (1) | 0-1 | ✨ |
| `WPC+CJRD` | Get the WPalaControl chrono (JSON) | | ✨ |
| `WPC+CJWR+{json}` | Save the WPalaControl chrono (same JSON as `WPC+CJRD`, only the keys present are changed) | JSON | ✨ |

## Published MQTT values

Values published automatically every "Upload Period":

| Key | Meaning | Unit |
| --- | ------- | ---- |
| `STATUS`, `LSTATUS`, `FSTATUS` | Stove status | |
| `T1`, `T2`, `T3`, `T4`, `T5` | Stove temperatures | °C |
| `F1V`, `F2V`, `F2L`, `F2LF` | Fan values (meaning depends on your stove model) | |
| `F1RPM` | Fan 1 speed | rpm |
| `F3L`, `F4L` | Fan 3 / Fan 4 levels (if supported by the stove) | 0-5 |
| `F3S`, `F4S` | Fan 3 / Fan 4 values (if supported by the stove) | |
| `IGN` | Ignition counter | |
| `IGNERRORS` | Ignition error counter | |
| `POWERTIME` | Total heating time | hour:minute |
| `HEATTIME` | Unknown meaning | hour:minute |
| `SERVICETIME` | Heating time since last maintenance | hour:minute |
| `ONTIME` | Time since last power ON | hour:minute |
| `OVERTMPERRORS` | Overtemperature error counter | |
| `PQT` | Wood pellet consumption | kg |
| `STOVE_DATETIME` | Stove date and time | |
| `STOVE_WDAY` | Stove week day | |
| `SETP` | Current Set Point (desired temperature) | °C |
| `SECO` | ECO Mode restart temperature threshold (PAR50: 6 -> 0.6°C) | °C |
| `BECO` | ECO Mode active | |
| `PWR` | Current power | 1-5 |
| `FDR` | Feeder ON time of each feed cycle | s |
| `DP_TARGET` | Delta pressure target | mPa |
| `DP_PRESS` | Actual delta pressure | mPa |
| `CLOCK_SOURCE` | Where the WPalaControl time comes from: `Network time`, `WPalaControl clock`, `Stove clock`, `Unknown` | |
| `CHRONO_ENABLED` | Chrono in use (stove or WPalaControl) on: `1` / off: `0` | |
| `CHRONO_PROGRAM` | Program of the running slot of the WPalaControl chrono, `Between slots`, `Paused`, `Chrono off`, or `Stove chrono` when the stove chrono is used | |
| `TIMER` | What the Timer will do: `On at 12:30`, `Off at 06:30 tomorrow` (`On in 45 min` while the time is unknown), `No timer` | |
| `TIMER_PRESET` | Preset delay of the Timer, as offered by the Home Assistant **Set timer** select: `On in 30 min`, `On in 1 h`, ... `Off in 8 h`, `Other` for another delay, `No timer` | |

## Troubleshooting

| Problem | What to check |
| --- | --- |
| **Overview** page shows **Stove not answering** | Check that the stove is powered and use the provided cable. If you built it yourself, check the cable type: **crossed** for hardware V1.x, **straight** for V2.x |
| `wpalacontrol.local` does not open | Some devices (e.g. Android, some Windows setups) don't support mDNS: use the module IP address (shown in your router) |
| Wrong Wi-Fi settings, module unreachable | If it can't connect, the module starts its own access point: connect to it and go to <http://192.168.4.1>. You can also press the RST button 3 times to start in [Recovery Mode](#recovery-mode) |
| Web Password forgotten | Press the RST button 3 times to start in [Recovery Mode](#recovery-mode): the password is not requested, so you can change it in **Settings** → **System** |
| Online Update fails | The module needs Internet access. If you configured a static IP, make sure Gateway and DNS are set (not needed with DHCP) |
| Nothing published on MQTT | **Overview** page → **Home Automation** shows the connection state and the last publish result. When the broker can't be reached, the module tries again after 20 seconds, then waits 20 seconds more after each failed attempt (up to 2 minutes) |
| Stove clock is wrong | Enable **Synchronize stove clock** in **Settings** → **Stove** (the NTP server must be reachable: Internet access, or a local server set in **Settings** → **System**) |

## Recovery Mode

Recovery Mode gives you access to the module when you can't reach it normally, without losing its configuration. Use it when:

- the module can't be reached after a Wi-Fi settings change (wrong SSID, password or static IP)
- you forgot the **Web Password**

**Enter Recovery Mode**:

- press the **RST** button (accessible on the side of the box) **3 times in a row**, each press within 5 seconds of the previous one
- only presses of the RST button are counted: unplugging/replugging the module does not trigger Recovery Mode

**In Recovery Mode**:

- the module does not connect to your Wi-Fi network: it only starts its own (SSID and password in [First boot](#first-boot)). Connect to it and go to <http://192.168.4.1>
- the **Web Password** is not requested
- the stored configuration is loaded but not modified: nothing is erased

**Leave Recovery Mode**:

- save the settings (e.g. **Settings** → **WiFi** or **Settings** → **System**), after a confirmation: the module goes back to normal operation immediately (connection to your Wi-Fi network, **Web Password** if set). Reconnect your device to your Wi-Fi network and open the module address
- or reboot the module: it starts normally with its stored configuration
