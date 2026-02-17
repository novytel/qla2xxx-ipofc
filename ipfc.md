# IP over Fibre Channel (IPoFC) on kernel 6.12 — QLogic qla2xxx

## Overview

IPoFC (RFC 2625) network driver grafted onto the openSUSE Leap 16.0 in-tree
`qla2xxx` driver (kernel 6.12.0-160000.9). Two-module architecture:

- **qla2xxx.ko** — FC HBA SCSI driver with IP hooks (mailbox init, IOCB
  handlers, host list, buffer pool management)
- **qla2xip.ko** — Standalone IP network driver that attaches via a "backdoor"
  inquiry/enable API exported by qla2xxx

## Firmware Compatibility (CRITICAL)

**The firmware must have IP support compiled in.** Check `fw_attributes` BIT_1:

```bash
# After loading qla2xxx, check dmesg for fw_attributes in parentheses:
dmesg | grep 'qla2xxx.*fw='
# Example: fw=4.00.23 (07)  ← 0x07, BIT_1=1 → IP supported
# Example: fw=8.07.00 (90d5) ← 0x90d5, BIT_1=0 → NO IP support
```

Or check at runtime:
```bash
cat /sys/class/scsi_host/host*/fw_attr
```

### Known firmware IP support status

| Chip     | Generation | Firmware    | fw_attributes | BIT_1 (IP) | Status        |
|----------|-----------|-------------|---------------|------------|---------------|
| ISP2432  | 4Gb       | 4.00.23     | 0x07          | SET        | **Supported** |
| ISP2432  | 4Gb       | 8.07.00     | 0x9496        | SET        | **Tested, 1.42 Gbps** |
| ISP2532  | 8Gb       | 5.03.01     | 0xd5          | NOT SET    | No IP         |
| ISP2532  | 8Gb       | 8.07.00     | 0x90d5        | NOT SET    | No IP         |

**ISP2532 (QLE2562/QLE2564, 8Gb) firmware has never shipped with IP support.**
The MBC_INITIALIZE_IP mailbox command (0x77) returns MB0=0x4001 (Invalid
Command). This is a firmware limitation — no driver change can fix it.

**ISP2432 (QLE2460/QLE2462, 4Gb) firmware does support IP** with firmware
versions that have BIT_1 set in fw_attributes. Use ISP24xx cards for IPoFC.

## What Was Done

### Driver adaptations for kernel 6.12

The IPoFC code (originally from qla2xxx 8.01.07 / 8.07.00-34 era) was ported
to the openSUSE 6.12 in-tree qla2xxx. Key changes:

**Base driver grafts (qla2xxx.ko):**
- `qla_def.h` — Added `ip` struct and `ip_list` to `scsi_qla_host_t`
- `qla_os.c` — Added `qla_hostlist` / `qla_hostlist_lock` globals (exported),
  IP list insertion in probe path
- `qla_isr.c` — Added IP IOCB case handlers (0x3B send complete, 0x3C receive,
  0x3D buffer pool ack) in `qla24xx_process_response_queue()`
- `qla_init.c` — Copy `ip_port_name` alongside `port_name` at 3 ICB locations
- `qla_mbx.c` — Removed `static` from `qla2x00_mailbox_command()` so IP code
  can issue mailbox commands
- `qla_gbl.h` — Added IP function declarations and extern globals
- `qla_ip.c` — Fully rewritten IP backend for 6.12 APIs
- `qla_ip.h` — IP IOCB structures and RFC 2625 headers

**IP network driver (qla2xip.ko):**
- `qla2xip.c` — Fully adapted for kernel 6.12
- `qla2xip.h` — Private data structures

### API migrations (2015 → 6.12)

| Old API (2015)                        | New API (6.12)                                    |
|---------------------------------------|---------------------------------------------------|
| `qla2x00_req_pkt()`                  | `__qla2x00_alloc_iocbs(qpair, NULL)`             |
| `qla2x00_isp_cmd()`                  | `qla2x00_start_iocbs(vha, req)`                  |
| `pci_alloc_consistent()`             | `dma_alloc_coherent()`                            |
| `pci_map_single()`                   | `dma_map_single()`                                |
| `init_timer()` + `.data`/`.function` | `timer_setup()` + `from_timer()`                  |
| `dev->trans_start = jiffies`         | `netif_trans_update(dev)`                         |
| `memcpy(dev->dev_addr, ...)`         | `dev_addr_set(dev, ...)`                          |
| `.ndo_do_ioctl`                      | `.ndo_siocdevprivate`                             |
| `cont_a64_entry_t.dseg_0_address[]`  | `cont_a64_entry_t.dsd[].address` (`struct dsd64`) |

### Additional API migrations for kernel 6.18

| Old API (6.12)                        | New API (6.18)                                    |
|---------------------------------------|---------------------------------------------------|
| `del_timer_sync()`                   | `timer_delete_sync()`                             |
| `del_timer()`                        | `timer_delete()`                                  |
| `from_timer()`                       | `timer_container_of()`                            |
| `struct bin_attribute *`             | `const struct bin_attribute *` (sysfs callbacks)  |

### ISP25xx additions

Added `IS_QLA25XX()` checks alongside `IS_QLA24XX()`/`IS_QLA54XX()` in:
- `qla2x00_ip_enable()` — chip gate for IP initialization
- `qla2x00_ip_inquiry()` — chip gate + 64-bit addressing flag
- `qla2x00_get_ip_loopid()` — broadcast loop ID selection

## Build Instructions

### Prerequisites

```bash
sudo zypper in -y gcc make kernel-default-devel kernel-source
```

### Build (out-of-tree)

```bash
# Copy source to build host
rsync -a /home/mars/Novytel/qla2xxx-ipofc/ target:/tmp/qla2xxx-ipofc/

# Build on target (must match running kernel)
ssh target "cd /tmp/qla2xxx-ipofc && make -C /lib/modules/\$(uname -r)/build M=\$(pwd) modules"
```

### Load

```bash
# Save module state
lsmod | grep qla > /tmp/qla_modules_before.txt

# Swap driver (only if HBA is NOT used for storage)
sudo modprobe -r qla2xxx
sudo modprobe scsi_transport_fc
sudo modprobe nvme_fc
sudo insmod /tmp/qla2xxx-ipofc/qla2xxx.ko
sudo insmod /tmp/qla2xxx-ipofc/qla2xip.ko
```

### Configure IP

```bash
# Node A
sudo ip addr add 192.0.2.1/30 dev fc0
sudo ip link set fc0 up

# Node B
sudo ip addr add 192.0.2.2/30 dev fc0
sudo ip link set fc0 up

# Test
ping -c 5 192.0.2.2
```

### Restore

```bash
sudo modprobe -r qla2xip
sudo modprobe -r qla2xxx
sudo modprobe qla2xxx   # restores in-tree driver
```

## Test Results

### ISP2532 (2025-02-14)

**Hardware:** QLE2564 (ISP2532, 8Gb quad-port) on bt38/bt39, openSUSE Leap 16.0,
kernel 6.12.0-160000.9-default, firmware 8.07.00.

**Build:** Both qla2xxx.ko and qla2xip.ko compile and link successfully.

**Runtime:** qla2xxx.ko loads and detects all 4 ISP2532 ports. FC link comes up
at 8 Gbps on cabled ports. qla2xip.ko loads but fails at IP enable:

```
qla24xx_ip_initialize: MBC_INITIALIZE_IP failed 102 MB0 4001
```

MB0=0x4001 = "Invalid Command" — the ISP2532 firmware does not implement the
IP initialization mailbox command. `fw_attributes = 0x90d5`, BIT_1 (IP) = 0.

**Conclusion:** ISP2532 firmware lacks IP support. No driver fix possible.

### ISP2432 (2025-02-17)

**Hardware:** 2x QLE2462 (ISP2432, 4Gb dual-port) cross-linked in same machine,
openSUSE Tumbleweed, kernel 6.18.9-1-default, firmware 8.07.00.

**Setup:** fc0 (192.0.2.1/30) in default namespace, fc2 (192.0.2.2/30) in
`fc_test` network namespace, cross-linked via direct FC cable.

**Results:**

| Test                    | Throughput     | Retransmissions | Notes                    |
|-------------------------|---------------|-----------------|--------------------------|
| Ping                    | 0.17 ms RTT   | —               | Real wire latency        |
| UDP 500 Mbps            | 500 Mbps       | 0% loss         |                          |
| UDP 2 Gbps              | ~2 Gbps        | 0% loss         | Near line rate           |
| UDP bidir 500M+500M     | 1 Gbps total   | 0% loss         |                          |
| TCP (default MSS)       | **1.42 Gbps**  | **0**           | Single stream, sustained |
| TCP 30s sustained       | 1.37 Gbps      | 1               | 4.78 GB transferred      |
| TCP bidirectional       | 1.3 Gbps total | 0               | 320+971 Mbps             |

**Bugs found and fixed during testing:**

1. **MTU/frame size mismatch (root cause of jimmyH's ~700 Mbps ceiling):**
   The ISP2432 firmware treats the configured MTU as the max FC-IP frame size
   *including* the 24-byte LLC/SNAP `packet_header`. The driver was setting
   Linux `dev->mtu = 4096`, allowing IP packets up to 4096 bytes. Combined
   with the 24-byte header, `byte_count` in the IOCB could reach 4120,
   exceeding the firmware's 4096-byte limit. This caused massive TCP
   retransmissions (100+/sec) and collapsed throughput to ~18 Mbps.
   **Fix:** `dev->mtu = qdev->mtu - sizeof(struct packet_header)` → 4072.
   Exact threshold confirmed: MSS 4032 (byte_count=4096) works; MSS 4033
   (byte_count=4097) fails.

2. **Return code mismatch:** `qla24xx_send_packet()` returned
   `QLA_MEMORY_ALLOC_FAILED` (0x103) on ring-full but `qla2xip_send()`
   checked for `QL_STATUS_RESOURCE_ERROR` (3). Fixed but not the TCP cause
   (path was never triggered in testing).

3. **TX queue depth:** Increased `MAX_SEND_PACKETS` from 32 to 128.
   Modest improvement (1.37 → 1.42 Gbps). Remaining bottleneck is
   per-packet interrupt overhead (no NAPI).

## Multi-Port Bonding

Linux bonding (`bond0`) over multiple FC ports **requires a FC fabric switch**
(Brocade, Cisco). Each point-to-point FC link is an isolated L2 domain — port A
can only reach the single port physically cabled to it. With direct cross-links,
a packet sent on fc1 can only reach fc3, never fc2, so round-robin striping
across ports fails (ARP can't resolve, packets misrouted).

With a fabric switch, all ports join the same L2 domain and bonding works
normally. Use `mode balance-rr` (mode 0) for bandwidth aggregation — 2 bonded
4Gb ports would yield ~2.8 Gbps aggregate TCP.

For direct cross-links without a switch, alternatives are:
- Single port at 1.4 Gbps (sufficient for most replication workloads)
- Separate IP subnets per link pair with ECMP routing
- Application-level striping (e.g. Longhorn can use multiple replica paths)

## Firmware Compatibility Notes

All tested ISP2432 firmware versions have IP support (BIT_1 set in
`fw_attributes`). The driver loads firmware from `/lib/firmware/ql2400_fw.bin`
(priority 1), falling back to card flash only if the file is missing. No
firmware update is needed.

| Card | Flash FW | Flash fw_attr | Running FW | Running fw_attr | IP |
|------|----------|---------------|------------|-----------------|-----|
| HPAE312A (HP OEM) | 4.00.90 | 0x130 | 8.07.00 | 0x9496 | Yes |
| QLE2462 (standard) | 8.01.02 | 0x33922 | 8.07.00 | 0x9496 | Yes |

**HP OEM cards (HPAE312A):** Work for IPoFC but lack MSI-X support (driver
rejects SSVID 0x103C/0x7041). Fall back to legacy IO-APIC interrupts. Prefer
standard QLE2460/QLE2462 for production.

## Known Limitations

- No NAPI polling — interrupt per packet limits throughput to ~1.4 Gbps per port
- No TSO/GSO — each packet submitted individually to firmware
- No multi-queue / RSS — all traffic on single CPU
- No ISP2532 firmware with IP support is known to exist
- Point-to-point only (no fabric switching tested)
- Not tested with concurrent SCSI storage traffic on same port
- Bonding requires FC fabric switch (see above)

## File Map

| File         | Role                                           |
|-------------|------------------------------------------------|
| `qla_ip.c`  | IP backend: mailbox init, buffer pool, send/recv |
| `qla_ip.h`  | IP IOCB structs, RFC 2625 headers               |
| `qla2xip.c` | Network driver: netdev ops, backdoor API client  |
| `qla2xip.h` | Private data structures for qla2xip              |
| `qla_def.h` | `ip` struct added to `scsi_qla_host_t`           |
| `qla_os.c`  | Host list globals, probe-path IP list insertion   |
| `qla_isr.c` | IP IOCB handlers in 24xx response queue          |
| `qla_init.c`| `ip_port_name` copy at ICB init                  |
| `qla_mbx.c` | `qla2x00_mailbox_command` made non-static        |
| `qla_gbl.h` | IP function/variable declarations                |
