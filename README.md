# qla2xxx-ipofc — IP over Fibre Channel for QLogic HBAs

Adds IP over Fibre Channel (RFC 2625) support to the Linux `qla2xxx` driver.
Two kernel modules:

- **qla2xxx.ko** — Modified FC HBA driver with IP mailbox/IOCB hooks
- **qla2xip.ko** — Network driver exposing `fc0`..`fcN` interfaces

## Status

**Working on kernel 6.12 / 6.18** (openSUSE Leap 16.0 / Tumbleweed).
ISP2432 (QLE2460/QLE2462/QLE2464, 4Gb) tested at **1.42 Gbps sustained TCP**
with zero retransmissions.

ISP2532 (8Gb) firmware lacks IP support — no driver fix possible.

## Quick Start

```bash
# Build (on target machine)
make -C /lib/modules/$(uname -r)/build M=$(pwd) modules

# Load
sudo modprobe -r qla2xxx
sudo insmod ./qla2xxx.ko
sudo insmod ./qla2xip.ko

# Configure
sudo ip addr add 192.0.2.1/30 dev fc0
sudo ip link set fc0 up
```

See [ipfc.md](ipfc.md) for detailed documentation, test results, and
firmware compatibility.

## History

- **QLogic** — Original IPoFC implementation (qla2xxx 8.01.07, ~2005)
- **[jimmyH](https://github.com/jimmyH/qla2xxx-ipofc)** — Re-introduced
  IPoFC onto qla2xxx 8.07.00 driver base
- **[Novytel](https://github.com/novytel/qla2xxx-ipofc)** — Ported to
  kernel 6.12/6.18, fixed MTU/frame-size bug (root cause of ~700 Mbps
  ceiling), ISP2432 tested at 1.42 Gbps

## License

GPL-2.0 (see [LICENSE.qla2xxx](LICENSE.qla2xxx))
