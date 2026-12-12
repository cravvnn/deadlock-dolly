# Dolly Link — MIT Blender Live-Sync Add-on

Bidirectional live camera, timeline, Stage light, and character pose sync between **Deadlock Dolly** and **Blender 3.6–4.x** over a local Windows Named Pipe (`\\.\pipe\DeadlockDollyLink`).

- **Zero open TCP/WebSocket ports**
- **Zero telemetry**
- **Zero external Python dependencies**

## Installation

1. In Deadlock Dolly, open **File → Blender Live-Sync (Dolly Link)…** and click **Export Blender Add-on (.zip)…**.
2. In Blender, open **Edit → Preferences → Add-ons → Install…** and choose `dolly_link_blender_addon.zip`.
3. Enable **Import-Export: Dolly Link (Deadlock Dolly Live-Sync)**.
4. Start the host in Deadlock Dolly, then open Blender's 3D Viewport sidebar (`N` → **Dolly Link**) and click **Connect to Dolly**.

## License

MIT License (same as Deadlock Dolly).
