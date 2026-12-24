# iccnvs4_tool — ICC NVS DDD-state dump & write-test payload

Source: [`payloads/iccnvs4_tool.c`](../payloads/iccnvs4_tool.c)

A collaboration payload for the open question in
[`NVS_WRITE_RESEARCH.md`](NVS_WRITE_RESEARCH.md): what does the DDD-state
record at `/dev/iccnvs4` offset `0x1000` look like across different consoles,
firmwares and pairing states, and does a plain `pwrite()` to that partition
stick?

It is **safe by default** — a default build only reads. It:

1. Dumps three regions of `/dev/iccnvs4` (header `0x0`, factory `0xc30`,
   DDD-state `0x1000`), 64 bytes each, to the log and to binary backup files.
2. Writes a **redacted** copy of the `0x1000` record that is safe to post
   publicly (the 4 console-unique bytes at `0x1010`–`0x1013` are blanked to
   `AA`), and decodes byte 0 into the pairing-state name.
3. Runs a **non-destructive write self-test**: it reads 8 bytes at `0xc30`
   and writes the *same* 8 bytes back (identity write — this is exactly what
   Sony's SceSysCore does), then re-reads to report whether `pwrite()` is
   honoured on your firmware. No data changes.

The only destructive action — flipping the state byte at `0x1000` — is behind
a compile switch that is **off**.

## Build

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
cd payloads
make iccnvs4_tool.elf
```

## Run

Deploy over TCP to the ELF loader, then pick up the output:

```bash
make deploy-iccnvs4_tool PS5_HOST=<ps5-ip> PS5_PORT=9021
```

Output goes to a mounted USB stick (`/mnt/usb0`…`/mnt/usb3`) if present, else
`/data`:

- `iccnvs4_tool.txt` — human-readable log (dumps, self-test result, decoded
  state). **This is what you share** after checking the redaction.
- `iccnvs4_0x0000.bin`, `iccnvs4_0x0c30.bin`, `iccnvs4_0x1000.bin` — full,
  **unredacted** backups. Keep these private; they are your rollback copy.

## How to contribute a dump

If you have a drive in **any** known state, a read-only run is the most useful
thing you can share:

- **Working / normally paired drive** → state byte `0x00` (`PAIRED`)
- **Never account-paired** → `0x05` (`FACTORY_PAIRED`)
- **Stuck like this research** → `0x04` (`DELETE_INCOMPLETE`)

Post the `iccnvs4_tool.txt` block for the `0x1000` region (the redacted one)
plus your model and firmware. Comparing a valid `PAIRED` record against a
`DELETE_INCOMPLETE` one is what tells us whether flipping byte 0 alone yields a
structurally valid record, and whether a MAC covers the rest.

## Enabling the state write (advanced, at your own risk)

Read [`NVS_WRITE_RESEARCH.md`](NVS_WRITE_RESEARCH.md) first. Only attempt this
on a console you can afford to lose the DDD pairing on. Back up first (a
read-only run already produced `iccnvs4_0x1000.bin`).

```bash
# force PAIRED
make clean
CFLAGS_EXTRA="-DDO_STATE_WRITE=1 -DSTATE_WRITE_VALUE=0x00" make iccnvs4_tool.elf
# rollback to DELETE_INCOMPLETE
CFLAGS_EXTRA="-DDO_STATE_WRITE=1 -DSTATE_WRITE_VALUE=0x04" make iccnvs4_tool.elf
```

(If your Makefile does not forward `CFLAGS_EXTRA`, pass the `-D` flags to
`prospero-clang` directly, or add them to `CFLAGS`.) When enabled, the tool
backs up the full record to `iccnvs4_0x1000.pre.bin` before writing, writes one
byte, and reports the before/after state and a rollback command.

## Known risks

The write path is proven for `0xc30` by SceSysCore, but the `0x1000` record may
carry a MAC/signature (the redacted bytes could be exactly that) or be
cross-checked by ICC firmware against `0xc30`. A bad write could cause the ICC
to reset the partition to factory on next boot, erasing stored pairing
material. See [`NVS_WRITE_RESEARCH.md`](NVS_WRITE_RESEARCH.md) and
[`ICC_NVS.md`](ICC_NVS.md).
