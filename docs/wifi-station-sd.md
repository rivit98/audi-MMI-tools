# Wi-Fi station from the SD card: shell and file transfer over a phone hotspot

Can the head unit (P1001, board rev 51) join a phone hotspot and give the
laptop a shell and a way to upload binaries, started on demand from the
runner and with nothing installed on the unit? This covers what the
toolkit's `wifi-sta` module provides, what P1001 has for remote access, and
a runner design built from both.

Every claim is labelled:

- **[confirmed]**: read from the P1001 rev 51 images or the module's
  scripts (path given).
- **[inferred]**: follows from confirmed facts, not exercised.
- **[unverified]**: an assumption, not checked yet.

Paths: the IFS tree is
`third_party/HN+R_EU_AU_P1001/extracted/MU9411/ifs-root/51/mnt/ifs-root/`,
the efs-system tree is
`third_party/decomp/P1001_rev51/work/config_survey/efs/mnt/efs-system/`,
the module is `../../modules/wifi-sta/` (repo root `modules/wifi-sta/`).

**Status:** design only, nothing built or run on the car.

---

## 1. Summary

```
 phone hotspot (2.4 GHz, WPA2-PSK)        laptop on the same hotspot
      ▲  en6, DHCP lease                        │
      │                                         │ nc / telnet
 88W8688 in station mode: devn-mv8688sta.so + sd8688.bin + wpa_supplicant
      │  copied from the card to /fs/tmpfs, started by a runner app
      ▼
 pf on en6: DHCP replies + the inbound list only
      ▼
 inetd (own config) ── 2323: root ksh, no password
                    ── 2324: upload   (cat > file)
                    ── 2325: download (cat file)
```

- `sta-mode.sh` (the module's station switch) is RAM-only and runs from
  any directory. Only the module's installer writes to the unit.
- SSH is not needed: P1001 has `inetd`, `telnetd` and `login`, and
  `inetd` serves any command on any port.
- The station blocks everything inbound on `en6` except DHCP replies and
  an allow-list (§4). The shell ports must be on that list.
- Without the LAN-mode flag the station has its lease and subnet but no
  default route and no DNS (§6.3). That is enough for a shell from the
  hotspot.

---

## 2. What `wifi-sta` provides

**[confirmed]** The factory driver `devnp-mv8688uap.so` is Marvell's
access-point (uAP) driver and cannot run station mode; the module ships a
new station driver, `wpa_supplicant` 2.11, Marvell's station firmware and
`jitter-egd` (the unit has no `/dev/random` or `/dev/urandom`; `wpa_supplicant` reads its
random bytes from `jitter-egd` on `127.0.0.1:708`). See
`research/WIFI_STATION_MODE.md`.

**[confirmed]** `payload/sta-mode.sh` has three commands:

- `start [-n] [-r dir] [-c config]`: checks, detaches `uap0`, mounts the
  station driver as `en6`, starts `wpa_supplicant` and `dhcp.client`,
  then waits up to 300 s for a verdict. `-n` only checks. Exit 0 OK,
  2 refused or FAIL, 3 PARTIAL. A second `start` only prints the status.
- `status`: what is up, and OK / PARTIAL / FAIL.
- `stop`: takes the station down and re-mounts the factory driver. The
  access point then has no SSID; a restart brings it back.

All state is in `/fs/tmpfs/mmi-sta`. After the start a keeper loop runs
until the restart or a `stop`; every 10 s it restarts `wpa_supplicant` or
`dhcp.client` if one has exited. Station and access point cannot run
together: the chip holds one firmware at a time.

**[confirmed]** `start` refuses unless:

- three factory files match the unit the module was validated on (9411,
  K0942, MU 1038). P1001 rev 51 matches all three:

  | File | Expected `cksum` | P1001 rev 51 |
  |---|---|---|
  | `/lib/dll/devnp-mv8688uap.so` | `1022510863 93538` | same (IFS) |
  | `/usr/sbin/dhcp.client` | `263280565 57048` | same (IFS) |
  | `/etc/dhcp/dhcp-up` | `3046797907 6292` | same (efs-system `pss/nws/usr/bin/dhcp-up`) |

- `/mnt/efs-system/RSE` is absent (the stock P1001 efs-system has none);
- `uap0` is up with its factory MAC. The station takes that MAC. On cars
  without Audi connect, `uap0` may be off in the WLAN dataset (GEM
  diagnose > settings > wlan_settings > WLAN activation, per 3
  `0x00140032`);
- no default route exists, so no USB Ethernet adapter (`en5`) may hold
  one;
- the empty file `/HBpersistence/DLinkReplacesPPP` exists (§6.3).

**[confirmed]** The driver moves frames through the FPGA packet engine
by default and falls back to word-by-word reads if the engine does not
start. The module's README gives ~12 Mbit/s at ~28 % `io-pkt` CPU with the
engine, ~7 Mbit/s at ~50 % without it, and ~1.6 Mbit/s through an iPhone
hotspot.

**[confirmed]** What the installer adds and a card-only run does not need:
the HDD copy (`/mnt/persistence/wifi-sta`), the start-up block in
`/mnt/efs-system/lsd/lsd.sh`, and the `WifiClient.esd` GEM screen.

---

## 3. Choosing the hotspot

**[confirmed]** The unit does not scan or offer a choice: it joins a
network listed in a `wpa_supplicant` configuration file. `sta-mode.sh`
accepts 1 to 4 `network={...}` blocks, each with one `ssid=` and
`key_mgmt=WPA-PSK`, owned by root, mode 600. `wpa_supplicant` joins
whichever it finds (`priority=` prefers one).

```
network={
    ssid="My Phone"
    psk=<64 hex digits from: wpa_passphrase "My Phone" "passphrase">
    key_mgmt=WPA-PSK
}
```

Using the hex `psk` keeps the passphrase off the card. The card copy goes
to `/fs/tmpfs` and gets mode 600 there (FAT has no modes). The module's
`tools/hotspot-conf.html` makes the file offline in a browser.

**[confirmed]** The 88W8688 is 2.4 GHz only and the supplicant runs
WPA2-PSK/CCMP: the hotspot must offer 2.4 GHz and WPA2 (iPhone: Maximise
Compatibility; Android: 2.4 GHz band, WPA2 or WPA2/WPA3).

---

## 4. Shell: telnet, not SSH

**[confirmed]** The SSH that `wifi-sta` serves on port 2222 is
[chundla/qnx632-openssh](https://github.com/chundla/qnx632-openssh)'s.
It is not packaged in the toolkit, has no released binaries (needs the
QNX 6.3.2 SDK or our toolchain), and its installer is locked to the test
unit's `lsd.sh` (`2252741285 11676`; stock P1001: `3702683410 3682`).

**[confirmed]** P1001 IFS has `/usr/sbin/inetd`, `/usr/sbin/telnetd`,
`/bin/login`, and `/etc/inetd.conf` enables `telnet ... in.telnetd`. The
toolkit's `usb-net` module already starts them
(`modules/usb-net/scripts/usb_net_run.sh`).

**[confirmed]** `sta-mode.sh` loads its own pf rules on `en6` before the
interface exists: DHCP replies in, everything else dropped. It admits
more only from an allow-list file, one entry per line (`icmp`,
`tcp <port>`, `udp <port>`, at most 16). Each entry is admitted from the
lease's own subnet to the lease's address, and follows a new lease. The
file's path is fixed in the script: `inbound_file=` →
`/mnt/efs-persist/wifi-sta/gem/inbound` (flash).

**[inferred]** The shell ports of §5.1 need `tcp 2323`, `tcp 2324` and
`tcp 2325` on that list. A card copy of `sta-mode.sh` with `inbound_file`
pointed into `/fs/tmpfs` keeps the list off flash.

- Port 23: `login`. **[confirmed]** P1001's efs-system `etc/shadow` has a
  password hash for root, so it needs the unit's root password. (The
  module's README says "no password" for its test unit.)
- Port 2323: `ksh -i` as root, no password.

No authentication or encryption: anyone on the hotspot gets root. On a
phone hotspot that is only the owner's devices.

---

## 5. File transfer

**[confirmed]** The unit has no `nc`, `base64`, `uudecode`, `tar`, `dd`,
`od` or `ftpd`; it has `cksum`, `sed`, `chmod`, `fs-nfs3` (efs-system
`usr/sbin`), `fs-cifs` (IFS `usr/sbin`) and `qconn` (efs-system `bin`).

### 5.1 Raw TCP through inetd (preferred)

`inetd` hands the accepted socket to the command as stdin/stdout, so one
`cat` per port is an upload or download channel.

On the unit:

```sh
mkdir -p /fs/tmpfs/up
echo 'cat > /fs/tmpfs/up/incoming' > /fs/tmpfs/recv.sh
echo 'cat /fs/tmpfs/up/outgoing'   > /fs/tmpfs/send.sh
cat > /dev/shmem/inetd_dev.conf <<EOF
2323 stream tcp nowait root /bin/ksh ksh -i
2324 stream tcp nowait root /bin/ksh ksh /fs/tmpfs/recv.sh
2325 stream tcp nowait root /bin/ksh ksh /fs/tmpfs/send.sh
EOF
/usr/sbin/inetd /dev/shmem/inetd_dev.conf &
```

On the laptop:

```sh
nc -N <mmi-ip> 2324 < mybin     # upload (traditional nc: -q1)
cksum mybin                     # compare with the unit
nc <mmi-ip> 2325 > out.bin      # download /fs/tmpfs/up/outgoing
```

Then over port 2323:

```sh
mv /fs/tmpfs/up/incoming /fs/tmpfs/up/mybin
chmod +x /fs/tmpfs/up/mybin
cksum /fs/tmpfs/up/mybin
```

One file per upload under a fixed name; `cksum` checks every transfer.
`/fs/tmpfs` is RAM and is cleared by a restart.

### 5.2 HTTP pull with the module's `fetch` [unverified]

`payload/fetch <url> [file]` is an HTTP GET (no HTTPS) built for SH4/QNX
in PCM-Forge. With a laptop running `python3 -m http.server`, the unit
pulls a file over the 2323 shell. No inbound port is needed for it. The
module's README says it was tested on a PCM 3.1, not yet on an MMI.
`payload/nettest <host> [port]` is the matching name lookup + TCP connect
check. Both need DNS or an IP on the lease's subnet; without the LAN-mode
flag only the second works (§6.3).

### 5.3 Mounting a laptop directory [unverified]

```sh
fs-nfs3 <laptop-ip>:/srv/mmi /mnt/lap
fs-cifs //<laptop>:<laptop-ip>:/share /mnt/lap <user> <pass>
```

Binaries then run straight from the laptop's build directory. Neither has
been tried on the unit. The QNX 6.3 NFS client may want UDP, which recent
Linux NFS servers disable by default; `fs-cifs` likely needs SMB1 on the
server (`server min protocol = NT1`). Both also need their reply ports
on the inbound list, or stateful rules for outbound connections.

### 5.4 The card

Binaries can still ride on the card in `apps/`, as the apps in this tree
do.

---

## 6. Runner design

### 6.1 Apps

The runner lists only ELF files in `apps/`, and `apps.conf` holds one line
per file name. So the station is two small C++ apps that spawn `ksh`:

- **`wifi`**: copies the payload and `hotspot.conf` to
  `/fs/tmpfs/wifi-sta`, sets the configuration to mode 600, writes the
  inbound list (`tcp 2323`..`2325`, `icmp`) into `/fs/tmpfs`, runs
  `sta-mode.sh start -r /fs/tmpfs/wifi-sta -c /fs/tmpfs/wifi-sta/hotspot.conf`,
  starts `inetd` with the §5.1 configuration, and logs the lease address
  and `sta-mode.sh status` to `var/`. Run again while the station is up,
  `start` only prints the status, so the same app is the status check.
- **`wifi_stop`**: `sta-mode.sh stop` and `slay inetd` for our own `inetd`.
  The access point stays without an SSID until a restart.

Everything runs from RAM, so the card can come out afterwards. A restart
returns the stock unit with its access point.

### 6.2 Process group

**[confirmed]** `start` puts its worker in the background with
`( trap '' 1; exec ksh sta-mode.sh __start ) &`: it ignores HUP but stays
in the caller's process group. `jitter-egd` starts the same way.

**[confirmed]** The runner spawns each app in a new process group and
KILLs that whole group at the `apps.conf` timeout (`src/runner/README.md`).

**[inferred]** If `start` outlives the app's timeout, the KILL also takes
the keeper, `wpa_supplicant`, `dhcp.client` and `jitter-egd`. The `wifi`
app must spawn `sta-mode.sh` in a process group of its own
(`SPAWN_SETGROUP`), and its timeout should exceed `start`'s 300 s wait.

### 6.3 The LAN-mode flag

**[confirmed]** `sta-mode.sh start` refuses without
`/HBpersistence/DLinkReplacesPPP` (an empty file; takes effect after a
restart). Its reason: only the flag's branch of the factory `dhcp-up`
gives the HMI the lease's default route and DNS, i.e. the MMI's online
services over the hotspot.

**[confirmed]** The factory `dhcp-up` (efs-system
`pss/nws/usr/bin/dhcp-up`), on every lease:

- without the flag: `route delete default` (the route `dhcp.client` set)
  and an empty `/etc/resolv.conf`;
- with the flag: keeps the default route, writes the lease's name servers
  (fallback `134.60.1.111`) to `/etc/resolv.conf`, clears `_CS_RESOLVE`.

**[inferred]** Without the flag the station still has its address and the
lease's subnet as a direct route, so the shell from a laptop on the same
hotspot works; the unit has no internet. `start`'s final checks want a
lease-only default route and name servers, so the verdict is PARTIAL
(exit 3), the expected result here. The `wifi` app's card copy of
`sta-mode.sh` drops the flag check; nothing is written to
`/HBpersistence`.

**[unverified]** Where `/etc/resolv.conf` lives on P1001. `dhcp-up`
deletes and recreates it on every lease, flag or not; `sta-mode.sh`
keeps a copy and `stop` puts it back. The module's comments say it is on
the system flash. If so, a lease is a flash write.

### 6.4 Open points [unverified]

- `jitter-egd` without the OpenSSH installation on P1001. The module's
  README reports it working on another K0942 unit.
- Telnet and `nc` from a laptop on the same phone hotspot: some phones
  isolate hotspot clients from each other. If so, the fallback is a
  connect-back shell (the unit connects out to the laptop), which needs
  no inbound rule.

---

## 7. Risks

- Station mode removes the car's access point until a restart; anything
  using `uap0` (phones on the car's Wi-Fi) loses it. USB AOA streaming is
  unaffected.
- Root shell with no password on 2323, plaintext.
- The card holds the hotspot `psk`.
- Broadcast frames drop (up to about 40 %) while Bluetooth audio streams;
  unicast is unaffected (from the module's README).
