# LFPowerGrid

**Build a power grid for your DayZ base.** Keep the lights on after sunset, light a doorway when someone approaches, or route power to separate rooms. Server owners set wiring limits and decide whether players can cut each other’s cables.

**[LF PowerGrid Wiki](https://powergrid.info/docs/getting-started/)** · [First circuit](#first-circuit) · [Server settings](#server-settings)

## First circuit

1. Deploy a **Solar Panel**, a **UPS Battery** and a **Ceiling Light** from their kits.
2. Hold the mod’s [cable reel](scripts/4_World/LFPG_Items.c) (`LFPG_CableReel`). Connect the panel’s output to the battery’s input, then the battery’s output to the light’s input.
3. Leave the battery output on. In daylight the [basic panel](scripts/4_World/LFPG_SolarPanel.c) supplies **20 units/s** and the [light](scripts/4_World/LFPG_LampDeviceBase.c) uses **10 units/s**. The [battery](scripts/4_World/LFPG_Battery.c) stores surplus energy and can keep the light on after sunset until its charge runs out.

**Try a different layout.** Put a [motion sensor](scripts/4_World/LFPG_MotionSensor.c) between the battery and the light to illuminate an entrance. For separate rooms, use a [splitter](scripts/4_World/LFPG_Splitter.c): one input, three outputs. Three ceiling lights draw **30 units/s**, more than one basic panel can supply.

## Server settings

Setting up a DayZ server? Follow the [server installation guide](https://powergrid.info/docs/installation/) to load Dabs Framework and register the mod's economy types.

This repository contains the mod source, not a ready-to-load PBO. [`config.cpp`](config.cpp) lists the required addons, including `DF_Scripts`, and [`include.lst`](include.lst) lists the file types copied by AddonBuilder.

On first load, the mod creates its [settings file](scripts/3_Game/LFPG_Settings.c) at `$profile:LF_PowerGrid\LF_PowerGrid.json`.

- `MaxWiresPerPlayer` and `MaxWiresPerDevice` limit cables per player and device.
- `AllowCutOthersWires` controls whether players may cut someone else’s cables. It defaults to `false`.
