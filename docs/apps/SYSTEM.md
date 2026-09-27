# System

System is Hotspotter's current device-status and settings surface. Shared display, storage, GPS, power, persistence, and input contracts are defined in [Architecture](../ARCHITECTURE.md); future device UX belongs in [Roadmap](../ROADMAP.md).

## Status

The System tab currently shows:

- battery percentage and measured voltage when available;
- current GPS latitude/longitude or no-current-fix state; and
- SD mounted/unavailable state.

The common header on primary tabs also presents compact GPS, SD, and battery status.

## Settings

The Settings screen currently edits:

- active display brightness;
- dim timeout;
- screen-off timeout;
- Wi-Fi list retention age;
- Wi-Fi list retention distance; and
- touch-screen recalibration.

Selecting **CALIBRATE TOUCH** reruns the same five-point calibration used when no valid stored calibration is available. The new calibration replaces the persisted touch calibration after it passes geometry validation. The action is temporarily disabled while characterization or shared connectivity work is active so calibration cannot pause an in-flight network operation.

Display policy is owned and persisted by `display_idle`. Wi-Fi list-retention policy is UI-owned and persisted separately through the internal persistent store.

List-retention settings control how long a recently absent Wi-Fi group may remain in presentation. They do not make a BSSID currently observed and do not authorize characterization or connectivity use.

## Current limitations

System does not currently provide profile management, SD-history maintenance/compaction, or broader diagnostic/event-history presentation.
