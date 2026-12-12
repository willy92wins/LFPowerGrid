# LFPowerGrid

**Build a power grid for your DayZ base.** Keep the lights on after sunset, light a doorway when someone approaches, or route power to separate rooms. Server owners set wiring limits and decide whether players can cut each other’s cables.

[First circuit](#first-circuit) · [Server settings](#server-settings) · [Español](#montaje-inicial)

![Circuit illustration: a solar panel feeds a UPS battery, which powers a ceiling light at night.](.github/showcase/solar-to-light.svg)

*Circuit illustration · Esquema: panel solar → batería UPS → luz de techo.*

## First circuit

1. Deploy a **Solar Panel**, a **UPS Battery** and a **Ceiling Light** from their kits.
2. Hold the mod’s [cable reel](scripts/4_World/LFPG_Items.c) (`LFPG_CableReel`). Connect the panel’s output to the battery’s input, then the battery’s output to the light’s input.
3. Leave the battery output on. In daylight the [basic panel](scripts/4_World/LFPG_SolarPanel.c) supplies **20 units/s** and the [light](scripts/4_World/LFPG_LampDeviceBase.c) uses **10**. The [battery](scripts/4_World/LFPG_Battery.c) stores surplus energy and can keep the light on after sunset until its charge runs out.

**Try a different layout.** Put a [motion sensor](scripts/4_World/LFPG_MotionSensor.c) between the battery and the light to illuminate an entrance. For separate rooms, use a [splitter](scripts/4_World/LFPG_Splitter.c): one input, three outputs. Three ceiling lights draw **30 units/s**, more than one basic panel can supply.

## Server settings

This repository contains the mod source, not a ready-to-load PBO. [`config.cpp`](config.cpp) lists the required addons, including `DF_Scripts`, and [`include.lst`](include.lst) lists the file types copied by AddonBuilder.

On first load, the mod creates its [settings file](scripts/3_Game/LFPG_Settings.c) at `$profile:LF_PowerGrid\LF_PowerGrid.json`.

- `MaxWiresPerPlayer` and `MaxWiresPerDevice` limit cables per player and device.
- `AllowCutOthersWires` controls whether players may cut someone else’s cables. It defaults to `false`.

## Montaje inicial

**Crea una red eléctrica para tu base de DayZ.** Puedes guardar energía para la noche, iluminar la entrada al detectar movimiento o repartir la electricidad entre varias habitaciones.

1. Coloca un **panel solar**, una **batería UPS** y una **luz de techo** con sus respectivos kits.
2. Con el carrete del mod (`LFPG_CableReel`) en la mano, conecta la salida del panel a la entrada de la batería. Después, conecta la salida de la batería a la entrada de la luz.
3. Deja activada la salida de la batería. De día, el panel básico genera **20 unidades/s** y la luz consume **10**. La batería almacena el excedente y, al anochecer, mantiene la luz encendida mientras le quede carga.

**Otras ideas.** Intercala un sensor de movimiento entre la batería y la luz para iluminar la entrada. Para llevar luz a varias habitaciones, usa un distribuidor de una entrada y tres salidas. Tres luces de techo consumen **30 unidades/s**, más de lo que genera un solo panel básico.

### Servidores

Este repositorio contiene el código fuente del mod, no un PBO listo para cargar. [`config.cpp`](config.cpp) indica las dependencias, entre ellas `DF_Scripts`. [`include.lst`](include.lst) enumera los tipos de archivo que copia AddonBuilder.

En la primera carga, el mod crea el [archivo de ajustes](scripts/3_Game/LFPG_Settings.c) en `$profile:LF_PowerGrid\LF_PowerGrid.json`.

- `MaxWiresPerPlayer` y `MaxWiresPerDevice` limitan los cables por jugador y por dispositivo.
- `AllowCutOthersWires` permite cortar cables ajenos. Por defecto está desactivado (`false`).
