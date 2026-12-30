# Schnusky Plugin Manager

*See which OBS plugins are out of date and keep them updated, without slowing OBS down at startup.*

> El diseño completo está en [SPEC.md](SPEC.md).

*[English below](#english)*

Plugin nativo para **OBS Studio** (C++ y Qt) que reúne lo que hoy hacen a medias el administrador de plugins de OBS y StreamUP:

- **Inventario** de todos los plugins cargados y de dónde vienen (núcleo, formato nuevo, formato legado, `Program Files`).
- **Versión instalada confiable**: primero el `manifest.json` del plugin, después el log de OBS (leído una sola vez) y la versión de la DLL; si nada responde, dice "desconocida" en vez de adivinar.
- **Versiones nuevas** desde GitHub Releases y el foro de OBS, con canal beta para los plugins que ya tienes en beta. Las versiones salen de un catálogo propio ([schnusky-plugin-catalog](https://github.com/hjmeneses/schnusky-plugin-catalog)) que una Action actualiza cada 6 h con todo el foro de OBS: una sola descarga en vez de una petición por plugin. Si el catálogo falla o tiene más de 48 h (o lo fuerzas en Ajustes), revisa cada plugin directo en GitHub y el foro; el catálogo de StreamUP queda como último recurso. Si el catálogo cambia el repo o la página de un plugin, se pide confirmación antes de instalar.
- **Solo lo que sirve para tu OBS**: antes de instalar revisa en la DLL para qué versión de OBS y de Qt se compiló; si un release trae varios archivos (`obs30`, `obs32`…) elige el correcto, y lo que pide un OBS más nuevo se muestra sin dejar instalarlo.
- **Plugins nuevos**: la pestaña "Nuevos" lista lo publicado o actualizado en el foro el último mes que sirve en tu sistema y no tienes, con notas (sin código fuente, pocas descargas, muy reciente) y un clic para instalar. En macOS y Linux lleva a su página del foro.
- **Instalar y actualizar** con respaldo y vuelta atrás, aplicado al cerrar OBS y siempre en el formato nuevo de OBS 32+.
- **Salud de la instalación y arreglos**: DLL duplicadas, plugins en formato legado o en `Program Files`, restos de versiones viejas, carpetas sueltas y DLL que ningún plugin usa. Cada arreglo se aplica al cerrar OBS, con respaldo y pidiendo permiso de administrador solo si hace falta.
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
4. Arreglos de salud. ✔
5. Plugins nuevos y fuentes propias. ✔
6. Catálogo de versiones propio. ✔

## Licencia

GPL-2.0, como OBS Studio.

---

## English

> The full design is in [SPEC.md](SPEC.md) (Spanish).

A native **OBS Studio** plugin (C++ and Qt) that combines what OBS's own plugin manager and StreamUP each do halfway:

- **Inventory** of every loaded plugin and where it comes from (core, new layout, legacy layout, `Program Files`).
- **Reliable installed version**: the plugin's `manifest.json` first, then the OBS log (read once) and the DLL version; if nothing answers it says "unknown" instead of guessing.
- **New versions** from GitHub Releases and the OBS forum, with a beta channel for plugins you already run in beta. Versions come from its own catalog ([schnusky-plugin-catalog](https://github.com/hjmeneses/schnusky-plugin-catalog)), which an Action refreshes every 6 hours with the whole OBS forum: one download instead of one request per plugin. If the catalog fails or is older than 48 hours (or you force it in Settings), it checks each plugin directly on GitHub and the forum; StreamUP's catalog is only a last resort. If the catalog changes a plugin's repository or page, installing asks for confirmation first.
- **Only what fits your OBS**: before installing it reads from the DLL which OBS and Qt version it was built for; when a release ships several files (`obs30`, `obs32`…) it picks the right one, and builds that need a newer OBS are shown but cannot be installed.
- **New plugins**: the "New" tab lists what was published or updated on the forum in the last month that runs on your system and you do not have yet, with notes (no source code, few downloads, very recent) and one click to install. On macOS and Linux it takes you to its forum page.
- **Install and update** with backup and rollback, applied when OBS closes and always in the OBS 32+ layout.
- **Installation health and fixes**: duplicate DLLs, plugins in the legacy layout or in `Program Files`, leftovers of old versions, stray folders and DLLs no plugin uses. Each fix is applied when OBS closes, with a backup, asking for administrator rights only when needed.
- **Nothing at startup**: it only checks when you open Tools → Schnusky Plugin Manager, or once a day in the background (can be turned off).

## Download and install

Get the latest [release](https://github.com/hjmeneses/schnusky-plugin-manager/releases/latest) (built for OBS 33):

- **Windows:** with OBS closed, unzip the `.zip` into `C:\ProgramData\obs-studio\plugins`.
- **Ubuntu:** `sudo apt install ./schnusky-plugin-manager-<version>-x86_64-linux-gnu.deb` (inventory and checks only).
- **macOS:** install the `.pkg` (inventory and checks only; built but untested).

Open it from **Tools → Schnusky Plugin Manager**.

## Milestones

1. Inventory and health (offline). ✔
2. Version checks. ✔
3. Install and update. ✔
4. Health fixes. ✔
5. New plugins and own sources. ✔
6. Own version catalog. ✔

## License

GPL-2.0, like OBS Studio.
