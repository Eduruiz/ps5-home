# PS5 Home

One page that lists the web pages of what runs on a jailbroken PS5
(payloads, homebrew), with their names and icons, so no port has to be
remembered. Open it from a phone, a PC or the console itself.

> **Beta (0.1.0).** Tested on one console only (firmware 13.20, Payload
> Manager by itsPLK). Reports from other setups are welcome.

<p>
  <img src="docs/screenshot-desktop-dark.png" alt="PS5 Home on a PC" width="640">
  <img src="docs/screenshot-phone-dark.png" alt="PS5 Home on a phone" width="180">
</p>

## What it does

- **Finds what runs on the console by itself.** Any payload or homebrew with
  a web page shows up with its title and icon (the page's own icon, or the
  installed app's `icon0.png` when the title matches one). Services with no
  page (FTP, klog, the ELF loader) are listed apart.
- **Same favorites everywhere.** Pin, reorder, rename and hide entries
  (Edit); this is kept on the console (`/data/ps5-home/prefs.json`), so every
  phone and PC sees the same list. Favorites that are off stay listed, with
  their last icon.
- **A tile in the Media tab.** Opens the page in the console's browser, with
  a QR code to open it on the phone. Deleted from the home screen, it is not
  put back at the next start; the page then offers to restore it.
- **Port 80 when free**: the console's address alone opens it
  (`http://<console-ip>/`). Otherwise port 8000. The address is shown in a
  notification at start.
- **English and Brazilian Portuguese**, chosen from the browser's language.
  Translations are welcome: see [TRANSLATING.md](TRANSLATING.md).

## Install

Download `ps5-home-v0.1.0.elf` from the
[releases](../../releases) and either:

- add it to **Payload Manager** (upload it, then launch it; add it to the
  autoload to have it at every boot), or
- send it to the ELF loader: `nc <console-ip> 9021 < ps5-home-v0.1.0.elf`.

Launching it again replaces the copy already running.

## Notes and limits

- Ports are found by trying to bind each one; nothing is sent for that.
  Each new service then gets a single connection to learn what it is, and
  known ones are left alone. The ELF loader ports (9020, 9021) are never
  sent anything.
- "console only" marks a service that listens only on the console itself:
  it opens from the console's browser, not from the phone.
- Log: `/data/ps5-home/log.txt`.

## Build

Needs the [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) (with its
zlib), Python 3 and clang.

```
make                 # build/ps5-home.elf
make release         # build/ps5-home-v<version>.elf
make deploy          # send it to the ELF loader (PS5_HOST, PS5_PORT)
make run-host        # the same page on the PC, port 8000 (PS5HOME_PORT, PS5HOME_DATA, PS5HOME_APPMETA)
```

## Credits

- The Media tile follows
  [ps5-web-file-manager](https://github.com/owendswang/ps5-web-file-manager)
  and [PS5-Download-Manager](https://github.com/jpemendonca/PS5-Download-Manager).
- [cJSON](https://github.com/DaveGamble/cJSON) (MIT),
  [qrcode-generator](https://github.com/kazuhikoarase/qrcode-generator) (MIT).

## License

GPL-3.0.
