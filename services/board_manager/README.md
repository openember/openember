# Board manager

Optional Linux mainboard service, enabled by `OPENEMBER_SERVICE_BOARD_MANAGER`.
Uses public board/v1 messages and a product-owned YAML wiring profile. No robot
model or GPIO mapping is built into the framework.

```sh
board_manager --config /path/to/board.yaml --robot ROBOT --connect tcp/127.0.0.1:7547
```

Starting this service **applies each configured GPIO initial level**. Run it only
with the intended product profile and hardware access permissions. It keeps GPIO
handles until shutdown, queries serial users without opening serial devices,
reads USB sysfs and bounds local storage utilities. It does not mount media,
change device modes or control robot motion.

Snapshots are published on `/board/state`; local authenticated status/refresh/
set_gpio requests use `/board/rpc`. The credential is created privately for the
service UID and is never exposed to a browser. Web roles remain a separate
gateway responsibility.

See [design and lifecycle](../../docs/design/board-management.md) and
openember-msgs `docs/board-contract.md` for validity, ownership and result semantics.
