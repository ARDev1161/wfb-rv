# Security

## What wfb-ng encryption gives

- Each side has a Curve25519 key pair: `drone.key` = drone secret + ground public key,
  `gs.key` = ground secret + drone public key (`wfb_keygen`).
- `wfb_tx` periodically creates a random session key and sends it sealed with `crypto_box` to the
  other side; data packets are encrypted and authenticated with ChaCha20-Poly1305.
- Packets that fail authentication are dropped (`dec_err` in `wfb_rx` stats).
- This covers every stream: video, adaptive-link reports and the IP tunnel.

Not hidden: that a link exists, its channel, timing and packet sizes. A stranger cannot watch the
video or inject packets without the keys.

## Keys of this rig

```bash
tools/newkeys.sh             # once: random pair + random 24-bit link id in keys/ (mode 700)
tools/newkeys.sh --force     # rotate: old keys move to keys/old-<timestamp>/
tools/push-key.sh            # install the board's part over the UART console
```

- `keys/drone.key` → only the board's `/userdata/wfb/drone.key` (mode 600).
- `keys/gs.key` → used by `gs/wfb-gs.sh`.
- `keys/link.conf` → random link id on both sides (not secret; keeps other wfb-ng rigs on the
  channel apart — the stock id `0x7505d6` is shared by every default setup).
- `keys/` is in `.gitignore`. Never commit it.

**The key is not in the firmware image.** `sdk/apply.sh` never puts it into the overlay, and
`tools/flash.sh` keeps the userdata partition, so a copy of the image does not decrypt the link.
This was checked by searching the built `rootfs.img` / `oem.img` / `update.img` for the key bytes
(and, as a control, finding the old key in an older image that still had it).

## Remote access

- **ssh** over the tunnel (10.5.0.2): `PasswordAuthentication no`, `PermitRootLogin
  prohibit-password`, keys from `/userdata/ssh/authorized_keys` (`tools/push-key.sh` installs
  `~/.ssh/id_ed25519.pub` or `$SSH_PUBKEY`). The host key is generated on the board on first boot
  and kept in `/userdata/ssh`; the image's own host keys are not used.
- **telnet** is disabled (it listened on all interfaces with a root shell and no encryption).
- Only holders of the link keys can reach the tunnel at all.

## What still gives access

- Physical access: the UART console has the SDK's default login (`root` / `luckfox`), and the
  SPI NAND can be read out (the key is in `/userdata`). Change the root password or disable the
  console login if that matters.
- The PC's `keys/` directory.
- Old firmware images built before the key was moved out (`luckfox-pico/IMAGE/...` may keep
  them) contain old, rotated keys — harmless after rotation, but don't publish them.
