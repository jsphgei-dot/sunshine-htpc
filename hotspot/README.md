# sunshine-hotspot

The PC's own WiFi network for Moonlight clients. Through a home router, touching a phone used as a touchscreen can
stall the video, while a network straight from the PC stays smooth. Sunshine doesn't run the network itself: it runs
this program as its `hotspot_command`, with `start` when Sunshine starts and `stop` when it closes, and tells paired
[moonlight-htpc](https://github.com/jsphgei-dot/moonlight-htpc) clients how to join it.

Anything else can run it the same way, and it can be swapped for any program that takes `start` and `stop` and writes
the same file.

## The file

`start` makes the file named by `hotspot_file` (passed as `SUNSHINE_HOTSPOT_FILE`) when it isn't there, readable only
by its user, and keeps it:

```json
{"ssid": "Sunshine MYPC", "password": "8 to 63 characters", "address": "10.42.0.1"}
```

Sunshine reads it on each request, so clients learn the network from the server info and the pairing QR code. Change
the name or password by editing it while the network is off.

## Linux

The network is an access point on a second interface of the WiFi card, beside the home WiFi connection, on the same
channel. It needs `iw`, `wpa_supplicant`, `dnsmasq` and `ip`, and a card that can run an access point beside a
connection (`iw list` shows `#{ managed } <= 1, #{ AP } <= 1`). firewalld, when there, gets a zone with Sunshine's ports.

Set it up once as root for the user Sunshine runs as. It copies itself to `/usr/local/lib/sunshine-hotspot` and adds a
systemd unit, a polkit rule that lets that user start and stop it, and the firewalld zone:

```
sudo ./sunshine-hotspot install --user "$USER" --file ~/.config/sunshine/hotspot.json
```

Then in `sunshine.conf`:

```
hotspot_file = /home/user/.config/sunshine/hotspot.json
hotspot_command = /usr/local/lib/sunshine-hotspot/sunshine-hotspot
```

`sudo /usr/local/lib/sunshine-hotspot/sunshine-hotspot uninstall` removes everything `install` made. In the AppImage
the program is `usr/bin/sunshine-hotspot` (`./sunshine.AppImage --appimage-extract` unpacks it).

## Windows

The network is Windows' Mobile hotspot, which needs no setup. `start` keeps the hotspot's own name, password and state,
and `stop` puts them back. The script is in the zip's `scripts` folder:

```
hotspot_file = C:\Users\user\AppData\Roaming\Sunshine\hotspot.json
hotspot_command = powershell -NoProfile -ExecutionPolicy Bypass -File "C:\Sunshine\scripts\sunshine-hotspot.ps1"
```
