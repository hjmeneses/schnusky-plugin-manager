# Schnusky Plugin Manager

*See which OBS plugins are out of date and keep them updated, without slowing OBS down at startup.*

> El diseño completo está en [SPEC.md](SPEC.md).

*[English below](#english)*

Plugin nativo para **OBS Studio** (C++ y Qt) que reúne lo que hoy hacen a medias el administrador de plugins de OBS y StreamUP:

- **Inventario** de todos los plugins cargados y de dónde vienen (núcleo, formato nuevo, formato legado, `Program Files`).
- **Versión instalada confiable**: primero el `manifest.json` del plugin, después el log de OBS (leído una sola vez) y la versión de la DLL; si nada responde, dice "desconocida" en vez de adivinar.
- **Versiones nuevas** desde GitHub Releases y el catálogo público de StreamUP, con canal beta para los plugins que ya tienes en beta.
- **Instalar y actualizar** con respaldo y vuelta atrás, aplicado al cerrar OBS y siempre en el formato nuevo de OBS 32+.
- **Salud de la instalación**: DLL duplicadas, plugins en formato legado, restos de versiones viejas y carpetas sueltas.
- **Nada al arrancar**: solo revisa cuando abres Herramientas → Schnusky Plugin Manager, o una vez al día en segundo plano (se puede apagar).

## Descarga e instalación

Descarga el último [release](https://github.com/hjmeneses/schnusky-plugin-manager/releases/latest) (compilado para OBS 33):

- **Windows:** con OBS cerrado, descomprime el `.zip` en `C:\ProgramData\obs-studio\plugins`.
- **Ubuntu:** `sudo apt install ./schnusky-plugin-manager-<versión>-x86_64-linux-gnu.deb` (solo inventario y chequeo).
- **macOS:** instala el `.pkg` (solo inventario y chequeo; compilado pero sin probar).

Se abre en **Herramientas → Schnusky Plugin Manager**.

## Hitos

1. Inventario y salud (sin red). ✔
2. Chequeo de versiones. ✔
3. Instalar y actualizar. ✔
4. Arreglos de salud (en curso).

## Licencia

GPL-2.0, como OBS Studio.

---

## English

> The full design is in [SPEC.md](SPEC.md) (Spanish).

A native **OBS Studio** plugin (C++ and Qt) that combines what OBS's own plugin manager and StreamUP each do halfway:

- **Inventory** of every loaded plugin and where it comes from (core, new layout, legacy layout, `Program Files`).
- **Reliable installed version**: the plugin's `manifest.json` first, then the OBS log (read once) and the DLL version; if nothing answers it says "unknown" instead of guessing.
- **New versions** from GitHub Releases and StreamUP's public catalog, with a beta channel for plugins you already run in beta.
- **Install and update** with backup and rollback, applied when OBS closes and always in the OBS 32+ layout.
- **Installation health**: duplicate DLLs, legacy-layout plugins, leftovers of old versions and stray folders.
- **Nothing at startup**: it only checks when you open Tools → Schnusky Plugin Manager, or once a day in the background (can be turned off).

## Download and install

Get the latest [release](https://github.com/hjmeneses/schnusky-plugin-manager/releases/latest) (built for OBS 33):

- **Windows:** with OBS closed, unzip the `.zip` into `C:\ProgramData\obs-studio\plugins`.
- **Ubuntu:** `sudo apt install ./schnusky-plugin-manager-<version>-x86_64-linux-gnu.deb` (inventory and checks only).
- **macOS:** install the `.pkg` (inventory and checks only; built but untested).

Open it from **Tools → Schnusky Plugin Manager**.

## License

GPL-2.0, like OBS Studio.
