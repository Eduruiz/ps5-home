# ps5-home

One page that lists the web pages of what runs on the PS5 (payloads,
homebrew), with their names and icons, so no port has to be remembered.

- Finds listening ports by trying to bind each one (nothing is sent to a port
  for that), confirms them with a connect, then asks each what it is: a
  banner (FTP, other) or an HTTP page (its `<title>` and icon).
- A page whose title matches an installed app gets that app's `icon0.png`
  (`/user/appmeta/<TITLE_ID>/`).
- Favorites, order, names and hidden entries are kept on the console
  (`/data/ps5-home/prefs.json`), the same for every phone and PC. Favorites
  that are off stay listed, with their last icon.
- Port 80 when free (open the console's address alone), else 8000.
- ELF loader ports (9020, 9021) are never sent anything.

```
make                 # build/ps5-home.elf
make deploy          # send it to the elf loader (PS5_HOST, PS5_PORT)
make run-host        # the same on the PC, port 8000 (PS5HOME_PORT, PS5HOME_DATA, PS5HOME_APPMETA)
```

Log: `/data/ps5-home/log.txt`.
