# Schnusky Plugin Manager: especificación

Estado: aprobada (2026-12-16). Hito 1 programado; ampliada el mismo día con el foro de OBS como fuente, la regla de segunda fuente, exportar/importar y el modo rescate.

## 1. Problema

Hoy el inventario y las actualizaciones de plugins de OBS se hacen a mano o con StreamUP:

- El administrador de OBS 33 solo activa/desactiva; no sabe de versiones nuevas y muestra nombre/versión solo si el plugin trae `data/manifest.json`.
- StreamUP (único uso: su chequeo de plugins) corre en **cada arranque**, en su propio hilo: baja su catálogo y lee el log una vez. (Corrección 2026-12-20: aquí decía que leía el log una vez por plugin y que causaba el hueco de 25–37 s tras "OBS finished loading". La relectura por plugin solo ocurre en sus peticiones de websocket, y el hueco era Advanced Scene Switcher recargando símbolos en el hilo de la interfaz.) No detecta plugins fuera de su catálogo (ninguno de los nuestros) ni los que no escriben versión en el log.
- Problemas reales encontrados a mano el 2026-12-16 que nadie avisa: DLL duplicadas (StreamUP, atkaudio), plugins en formato legado (`bin\64bit`), restos de versiones viejas en `Program Files`, carpetas `.bak` dentro de `plugins\`, plugins desactualizados (Background Removal 1.1.13, Live Background Removal Lite 3.6.0, jrDockie).

## 2. Objetivo

Un plugin nativo (C++/Qt, base obs-plugintemplate como los demás) que:

1. Hace inventario de todos los módulos cargados y de dónde vienen.
2. Dice qué versión hay instalada y cuál es la última, de forma confiable.
3. Instala/actualiza con respaldo y vuelta atrás, dejando el formato nuevo.
4. Avisa de problemas de instalación (duplicados, legado, restos).
5. **No cuesta nada al arrancar OBS.**

## 3. No objetivos (v1)

- Tienda/descubrimiento de plugins nuevos en la v1. Pasa a H5, solo desde el foro de OBS (sección 9c); buscar en GitHub sigue fuera.
- Activar/desactivar módulos: ya lo hace el administrador de OBS.
- Instalar en macOS/Linux. El código compila en las 3 plataformas (CI de la plantilla), pero instalar/actualizar es solo Windows en v1; en Linux/macOS solo inventario y chequeo.
- Temas de OBS (StreamUP los revisa con `[THEME_CHECK]`).

## 4. Interfaz

- Entrada en **Herramientas → Schnusky Plugin Manager…** (diálogo no modal, no dock).
- Tabla: plugin, origen (núcleo / nuevo / legado / Program Files), instalada, última, canal (estable/beta), estado, acción.
- Estados: al día, actualización disponible, versión desconocida, sin fuente, falló al cargar, problema de instalación.
- Pestaña "Salud": la lista de problemas de la sección 8 con su arreglo propuesto.
- Botón "Revisar ahora". Sin ventanas emergentes al arrancar OBS.

## 5. Inventario

Fuente: `obs_enum_modules()` → por módulo: nombre de archivo, ruta binaria, ruta de datos, si es núcleo (`obs_is_core_module`) o legado (`obs_is_legacy_module`).

Además se recorre el disco para lo que OBS no cargó:

- `C:\ProgramData\obs-studio\plugins\*` (nuevo y `bin\64bit`).
- `C:\Program Files\obs-studio\obs-plugins\64bit\*.dll` que no estén en la lista de núcleo.
- `%APPDATA%\obs-studio\plugins\*` si existe.
- Las líneas `Skipping legacy plugin` y `Failed to load` del log actual.

## 6. Versión instalada

Cadena de prioridad; la primera que responde gana y se muestra de dónde salió:

1. `data/manifest.json` → `version` (lo que lee OBS en `libobs/obs-module.c`).
2. Línea del log actual: la `searchString` del catálogo de StreamUP para ese módulo, o la genérica `[<módulo>] … version X.Y.Z`. **El log se lee una sola vez** y se indexa por módulo.
3. VERSIONINFO de la DLL, **descartándola si coincide con la versión de OBS** (caso jrDockie 1.5: Windows decía 32.0.1 porque se compiló dentro del árbol de OBS; se reconoce por ProductName "OBS Studio" o CompanyName "OBS Project"). Si ProductVersion trae `+metadatos` se usa FileVersion: los plugins .NET (xObsBrowserAutoRefresh, xObsAsyncImageSource) dicen `1.0.0+<commit>` cuando el autor no la define, aunque sean la 1.2.
4. Desconocida. Nunca se adivina.

## 7. Última versión

Se resuelve la fuente por módulo, en este orden:

1. `manifest.json` → `urls.repository` si es GitHub.
2. Archivo local de mapeo `plugin_config/schnusky-plugin-manager/sources.json` (módulo → repo o URL), editable desde la UI. Se precarga con nuestros 18 repos.
3. **Catálogo propio** (H6, 2026-12-22; repo hjmeneses/schnusky-plugin-catalog): `v1/catalog.json` con todo el foro, el módulo de cada plugin y su última versión ya confirmada en GitHub o el foro. Si está vivo (menos de 48 h), la versión sale de ahí sin pedir nada más; si no, sirve de mapa módulo → repo y foro para el modo directo. Reemplaza a la tabla `data/sources.json` del H5, que se mudó a ese repo (sus correcciones están en su `data/sources.json`).
4. Catálogo de StreamUP (`https://api.streamup.tips/plugins`, JSON público): `version`, `downloads.windows`, `url` del foro. Si `downloads.windows` es de GitHub Releases, se usa ese repo.
5. Página del recurso en el foro de OBS (`obsproject.com/forum/resources/<slug>.<id>/`), tomada de `sources.json` (del usuario o la propia) o del `url` del catálogo. La versión viene en el título: `<h1 class="p-title-value">… <span class="u-muted">2.0</span></h1>`. Una petición por plugin, solo al revisar.

Con un repo de GitHub: `GET /repos/{r}/releases` (sin autenticación, 60 peticiones/hora; se guarda ETag y se responde con 304 para no gastar cupo). Token de GitHub opcional en ajustes.

Revisado el 2026-12-16:

- RSS: los recursos **no** tienen (`resources/…/index.rss`, `updates.rss` y el de cada hilo responden "cannot be represented in this format", con cualquier User-Agent). El subforo de discusión de plugins sí (`forums/plugins.35/index.rss`, 20 hilos ≈ una semana), pero lo que sube un hilo son los comentarios: en los 6 más recientes ninguno era una actualización. No se usa.
- **Lo que sí se usa: la lista de plugins ordenada por última actualización**, `resources/categories/obs-studio-plugins.6/?order=last_update`. Una petición (caché de 1 h) trae los 20 plugins actualizados más recientemente (≈ un mes) con su versión en el título. Los plugins que aparecen ahí toman la versión de la lista sin abrir su página; los demás, de su página con caché de 24 h. Así se encontraron el 2026-12-16 dos actualizaciones que StreamUP no avisó: atkAudio 0.36.5 → 0.36.6 y Branch Output 1.0.13 → 1.1.2.
- Una fecha no es una versión: "Multiple RTMP outputs" pone `2020-05-17` en el foro; se descarta.
- El catálogo de StreamUP parece mantenerse a mano o por tandas: muchas entradas comparten fecha y minuto de actualización, 3 de 25 páginas del foro ya no existen (404) y siguen ahí, y faltan plugins recién actualizados (Trackspin, OBS Teleprompter).
- La API XenForo del foro pide clave (`no_api_key_in_request`). Por eso la versión se lee del HTML de la página del recurso.
- El foro también se queda atrás: Tuna dice v1.9.11 en el foro y 1.9.12 en GitHub (la instalada es 1.9.12). Con varias fuentes confirmadas se toma la versión más alta; una fuente más baja que la instalada nunca genera aviso.
- El catálogo de StreamUP se queda atrás: dice jrDockie 0.2.7 cuando el foro ya está en 2.0. Por eso el foro también corrige al catálogo, no solo cubre lo que falta en él.
- Cobertura con la instalación del usuario (141 módulos: 27 del núcleo, 18 nuestros, ~95 de terceros): 74 de terceros están en el catálogo, 21 no (Halsu AlphaTools/LensEffects, LiveVisionKit, ShaderFilter Plus, obs-auto-subtitle, urmuted, window-dock…). Esos van a `sources.json` una vez, a mano o desde la UI.

**Regla de segunda fuente:** "actualización disponible" solo se muestra si la versión instalada se conoce por manifest, log o VERSIONINFO creíble, y la última sale de GitHub Releases o del foro, o del catálogo confirmado por una de esas dos. Si el catálogo dice otra cosa que no se puede confirmar, el estado es "por confirmar", no "actualización disponible". Caso de prueba: xObsBrowserAutoRefresh parecía 1.0.0 contra 1.2 del catálogo, pero el log y FileVersion decían 1.2 (falso positivo).

Canal: si la versión instalada es prerelease (p. ej. `2.0.0-beta.2`), se sigue el canal beta de ese plugin; si no, solo estables. Se puede cambiar por plugin.

Comparación de versiones: semver con prerelease; formatos de 1 a 4 números como en StreamUP.

**Cuándo se consulta la red:** al abrir el diálogo o con "Revisar ahora". Opcional: una vez al día en segundo plano, 2 minutos después de que OBS termine de cargar, en un hilo propio y sin tocar el hilo de la UI. Caché en `plugin_config/schnusky-plugin-manager/cache.json` (24 h).

## 8. Salud de la instalación

| Problema | Cómo se detecta | Arreglo propuesto |
|---|---|---|
| DLL duplicada | mismo módulo en raíz y en `bin\64bit`, o en ProgramData y Program Files | quitar la copia que OBS salta (con respaldo) |
| Formato legado | DLL en `plugins\<m>\bin\64bit\` | mover a `plugins\<m>\` (solo si no hay instalador que la vuelva a poner; avisar en ese caso) |
| Plugin de terceros en Program Files | DLL en `obs-plugins\64bit` que no es del núcleo | ofrecer moverlo a ProgramData o reinstalar desde su fuente |
| Carpetas sueltas en `plugins\` | nombre que no corresponde a ningún módulo (`*.bak`, `*.1.37.0.bak`) | mover fuera, a la carpeta de respaldos |
| Sin manifest | módulo de terceros sin `data/manifest.json` | solo aviso |
| Falló al cargar | línea `Failed to load module` del log | aviso con la causa del log |

**Cómo se arregla (H4, 2026-12-18).** Cada arreglo es un trabajo más en `staging/<módulo>/job.txt` y lo aplica `schnusky-pm-apply.exe` al cerrar OBS, con el mismo respaldo, UAC y vuelta atrás que una actualización:

- `move` (legado y Program Files): las líneas `copy=<origen>|<destino relativo>` arman el formato nuevo en `staging/<módulo>/ready` antes de tocar nada; si falta un origen o una copia falla, no se cambia nada. Luego se respalda y se aplica como una actualización.
- `clean` (duplicado y carpeta suelta): solo se quita lo que sobra, respaldado. El respaldo lleva `fix.txt`; volver atrás de un `clean` devuelve lo quitado sin quitar el plugin bueno.
- **Qué usa cada plugin** (2026-12-20): en cadena desde la DLL de cada plugin, esté donde esté (núcleo, ProgramData, Program Files), de dos formas. La **tabla de importaciones** PE (normales y diferidas) es exacta: sin esas DLL Windows no carga el plugin. El **nombre como texto** (palabra en ASCII o UTF-16, con o sin `.dll`, porque `LoadLibrary("turbojpeg")` no lleva extensión) cubre lo que se carga a mano y las carpetas, pero puede ser coincidencia (`density`). Al mover un plugin de Program Files, lo que solo es suyo y lo importa se mueve; lo que usan otros, o una DLL que solo aparece como texto, se copia y se queda. Una carpeta con su propia `<nombre>.dll` es un plugin mal puesto, no una dependencia; una DLL que exporta `obs_module_load` es un plugin aunque OBS no la liste.
- **DLL sin dueño** (problema `OrphanDll`): las DLL y carpetas de `obs-plugins\64bit` que ningún plugin importa ni nombra. Se buscan solo con la ventana abierta y en su propio hilo (lee cientos de MB, ~10 s), nunca al arrancar OBS; se cancela al cerrar OBS. Se quitan con `clean` (con su `.pdb`), respaldadas; se devuelven desde el rescate. En el equipo del usuario, 2026-12-20: 13 entradas, ~254 MB (`adv-ss-plugins\` y opencv 4.5.3 del Advanced Scene Switcher viejo, `opencv_world455/460/470`, `locales\` de CEF, `QoirLib`, `uiohook`).
- No se mueve un plugin de Program Files instalado con MSI (una reparación lo volvería a poner): se ofrece actualizarlo o reinstalarlo. Si lo instaló Inno u otro, se quita su registro, respaldado.

## 9. Instalar y actualizar (Windows)

1. **Elegir el archivo**: del release, el asset `*windows-x64*.zip` primero, luego `.msi`. Si hay uno por marca de tarjeta gráfica (LocalVocal y CleanStream: `-amd`, `-nvidia`, `-generic`), el genérico, que corre en cualquier equipo; los de marca solo si no hay otro (2026-12-30: antes ganaba `-amd` por orden alfabético). Un `.exe` instalador solo se abre (nunca en silencio). Se muestran nombre, tamaño y SHA-256; si el archivo está firmado se muestra el firmante (Authenticode).
2. **Descargar y revisar** a `plugin_config/schnusky-plugin-manager/staging/<módulo>/`. Zip: rechazar rutas con `..` o absolutas; ubicar la DLL `<módulo>.dll` y `data/` aunque vengan en `bin/64bit`, en `<módulo>/` o planos. Si el zip no trae `<módulo>.dll`, el autor pudo renombrarla (`obs-frame-interleave-filter` 0.2.0 → `frame-interleave-filter` 0.3.0, 2026-12-29): se acepta la única DLL de plugin que se llama igual sin contar «obs» ni los guiones. Se instala con el nombre nuevo y en el mismo trabajo se quita la copia vieja (respaldada), porque con las dos OBS cargaría el plugin dos veces. Si ninguna se parece, o la nueva ya está instalada aparte, no se instala nada y se dice qué trae el zip.
3. **Preparar**: dejar en staging la estructura final `<módulo>/<módulo>.dll` + `data/` (formato nuevo).
4. **Aplicar al cerrar OBS**: una DLL cargada no se puede reemplazar. Al evento `OBS_FRONTEND_EVENT_EXIT` se lanza `schnusky-pm-apply.exe` (incluido en el plugin), que espera a que termine el proceso de OBS y entonces:
   - respalda la carpeta actual a `backups/<módulo>/<versión>/` (se guardan las 2 últimas);
   - copia la nueva;
   - si algo falla, restaura el respaldo;
   - escribe un resultado que el plugin muestra en el siguiente arranque, sin ventana emergente: un punto en el menú y el detalle en el diálogo.
   - Pide UAC solo si la carpeta destino no es escribible (pasa: `jjanamorphic-lens` y `k2i-voicebox` lo pidieron).
5. **Instaladores registrados** (revisado 2026-12-16: 13 entradas Inno y 1 MSI en "Aplicaciones instaladas", varias duplicadas o de plugins que ya no están; los 7 plugins tuyos que publican MSI también publican zip):
   - **MSI solo si el plugin se instaló con MSI**: entonces se usa el `.msi` del release con `msiexec /i … /passive` desde el aplicador, para que Windows quede al día. Si ese release no trae MSI, se usa el zip y antes `msiexec /x` del producto viejo.
   - **Inno u otro**: no se ejecuta su desinstalador (el de Inno comparte la carpeta de OBS; uno NSIS viejo de atkAudio apuntaba a toda la carpeta de plugins). Al actualizar se respalda su entrada (`reg export`) y su `unins###.exe/.dat`, y se quitan. Volver atrás las devuelve (`reg import`).
   - Se reconocen por nombre (`DisplayName` sin "version x" ni "(32-bit)") contra el módulo y el nombre del plugin. Los detalles del plugin los muestran.
6. **Volver atrás**: botón por plugin que restaura el último respaldo (también al cerrar OBS).
7. **Lista de archivos**: al instalar se guarda qué archivos puso cada plugin (`installed.json`), para desinstalar limpio y no dejar DLL huérfanas en `obs-plugins\64bit`.
8. **Foro de OBS** (sin repo de GitHub): `…/resources/<id>/download` sin sesión. Devuelve el archivo (jrDockie), una página "Choose file…" con un `<li>` por archivo (enlace `download?file=N` y el nombre en `contentRow-title`; se elige con el mismo puntaje que en GitHub), o una redirección a otro sitio (no se sigue como descarga). El tipo se reconoce por los primeros bytes: zip, 7z o MSI sí; un `.exe` no se ejecuta. Sin SHA-256 publicado.
9. **Modo rescate**: `schnusky-pm-apply.exe` también se puede abrir solo, con OBS cerrado, para cuando OBS no arranca por un plugin. Muestra los plugins instalados con sus respaldos y permite restaurar el último respaldo o apartar un plugin (moverlo a `backups\disabled\`) sin abrir OBS. No usa red.

## 9b. Exportar e importar

- **Exportar**: `plugins.json` con cada plugin que no es del núcleo: módulo, nombre, versión instalada y de dónde salió, fuente (repo de GitHub, página del foro o URL de `sources.json`) y canal. Sirve como respaldo de la lista y para pasar a otra máquina u OBS limpio.
- **Importar**: lee `plugins.json`, compara con lo instalado y ofrece instalar lo que falta con el mismo mecanismo de la sección 9 (staging y aplicar al cerrar OBS). Por defecto instala la última versión; opcionalmente la versión exportada, si su release todavía existe.
- Los plugins sin fuente conocida se exportan igual y se marcan "instalar a mano".

## 9c. Plugins nuevos (H5)

Pestaña **"Nuevos"**: lo publicado **o actualizado** en el foro de OBS en los últimos 30 días que sirve en este equipo y no está instalado. Hasta la 0.3.2 solo salía lo publicado por primera vez, y lo que el foro enseña arriba por estar recién actualizado (LocalVocal, Encoder Region of Interest Editor) parecía faltar.

- **De dónde sale**: la lista del foro por última actualización (`forum/plugins/?order=last_update`, la misma de la sección 7), en su orden; lo recién publicado también sale ahí. Se leen páginas de 20 hasta pasar los 30 días (hoy basta una; 3 como máximo), con caché de 24 h. De cada plugin, las plataformas, el OBS mínimo, el repo y los módulos salen del catálogo propio; la página del recurso solo se abre si es recién publicado, si el catálogo no trae su repo o en modo directo.
- **Ya instalado**: por id del foro, por nombre o por módulo del catálogo.
- **Columnas**: publicado y actualizado, cada uno con su fecha; en las notas, "nuevo" o "actualizado". Si el foro no dice las descargas (OBS Teleprompter se baja de otra página) sale "—", sin la nota de pocas descargas.
- **Filtro** con los campos de la página del recurso: *Supported Platforms* (el sistema en uso), *Supported Bit Versions* (64-bit), *Minimum OBS Studio Version* (≤ la versión de OBS en uso). Se muestran nombre, autor, fecha, descargas, *Source Code URL* y la descripción corta.
- **Solo plugins del foro.** La moderación aprueba la publicación, lo que baja el riesgo, pero no lo deja en cero: no audita el binario, las actualizaciones posteriores no se vuelven a aprobar y muchas descargas apuntan fuera del foro (GitHub Releases).
- **Marcas informativas, no bloqueos**: sin código fuente, menos de 100 descargas, publicado hace menos de 7 días.
- **Un clic por plugin**: "Instalar", "Ver en el foro" y "No me interesa" (no vuelve a salir). "Instalar" solo sale en Windows (sección 9); en macOS y Linux se descarga desde el foro. Nunca en lote ni automático. Se instala con el mismo aplicador de la sección 9 (staging y aplicar al cerrar OBS), sin respaldo previo porque no hay nada que respaldar.
- Se aceptan instaladores `.exe` si vienen de la página del foro o de su repo declarado, siempre abiertos a la vista y con confirmación (sección 11).
- Lo instalado desde aquí queda en `sources.json` como "módulo → página del foro": así el plugin ya tiene fuente para sus actualizaciones.
- Sin avisos al arrancar OBS: solo un número en la pestaña. Los detalles de un plugin muestran cuánto suma al arranque (del log), para que se vea su costo.

**Que el archivo sea para esta versión de OBS** (vale también para las actualizaciones de la sección 9, que hoy eligen el archivo solo por el nombre: `obs30`, `obs28-32`…):

1. **Antes de descargar**: el puntaje del nombre (sección 9.1) y el *Minimum OBS Studio Version* del foro. Con varios archivos y ninguno que se distinga, se pregunta en vez de adivinar.
2. **Después de descargar, en el binario y sin cargarlo**: la DLL exporta `obs_module_ver()`, que devuelve la `LIBOBS_API_VER` con que se compiló. En MSVC es `mov eax, imm32; ret` (`B8 xx xx xx xx C3`), a veces tras un `jmp` del enlazado incremental; se lee de la tabla de exportaciones. Con las importaciones PE (sección 8) se ve si usa `Qt5Core.dll` o `Qt6Core.dll`. Se rechaza, sin tocar nada instalado:
   - compilado para una versión **mayor** de OBS que la que corre (OBS no lo carga);
   - **Qt5** con OBS 28 o más nuevo (es de antes del cambio a Qt6: no carga o se cae).
   - Compilado para un OBS **más viejo** no es motivo de rechazo: en el equipo del usuario (2026-12-21) cargan bien plugins desde 26.1 (27.2.4 es la más común, 20 plugins) hasta 33.0.
   - Si `obs_module_ver` no se puede leer (otro compilador: xObsBrowserAutoRefresh es .NET, 1 de 80), cuenta solo el nombre y el foro, y se dice.
   - **Igual en GitHub**: un release suele traer varios artefactos (`obs27`, `obs28`, `obs30`, `obs32`, `obs33`…), y el nombre a veces no lo dice o lo dice mal. Se ordenan todos por puntaje (sección 9.1, el que cubre esta versión de OBS primero, luego el más nuevo de los anteriores) y se revisa el binario del elegido. **Si el binario no sirve, se prueba el siguiente** del mismo release, hasta 3 descargas. Si ninguno sirve, se avisa "este release no trae archivo para OBS X" y no se instala nada.
   - **Lo que pide un OBS más nuevo se muestra, pero no se descarga**: si el release (o la página del foro) trae un artefacto para una versión de OBS mayor que la que corre, aparece en los detalles del plugin y en la tabla como "versión X.Y para OBS 33 (tienes 32)", sin botón de instalar. Si es lo único que hay, el estado es "requiere OBS más nuevo" en lugar de "actualización disponible", y el contador del menú no lo cuenta. Así se sabe que conviene actualizar OBS sin arriesgar una instalación que no carga.
   - **Descarga del foro que manda a GitHub** (antes la redirección no se seguía, sección 9.8; el 2026-12-21, 8 de 25 recursos revisados mandan así a `releases/tag/…`). Si apunta a `github.com/<dueño>/<repo>/releases…`, se resuelve como ese repo: se usa el release que corresponde a la versión del foro y se eligen sus artefactos como arriba. El repo queda en `sources.json` para las siguientes revisiones. Cualquier otro sitio sigue sin seguirse.
   - **Instalar algo que no está** (pestaña "Nuevos"): el módulo no se sabe hasta abrir el archivo. Se descarga con una clave provisional (`forum-<id>`), el módulo es la DLL de 64 bits que exporta `obs_module_load` (con varias, la que se parece al título; si ninguna se distingue, error) y la carpeta de staging se renombra. Con MSI o `.exe` el módulo toma el nombre del recurso del foro.
3. **Instaladores `.exe`**: no se pueden revisar por dentro antes de correrlos. Solo para plugins nuevos (una actualización no corre `.exe`): el diálogo vuelve a preguntar ya sabiendo que es un instalador, y el aplicador lo abre a la vista al cerrar OBS (trabajo `installer`, `ShellExecuteEx`; él pide permiso si lo necesita) y anota su código de salida. Se revisa el nombre y el foro antes; al siguiente arranque se revisan la DLL instalada y el log (`Failed to load`), y si no sirve se ofrece desinstalar.

## 10. Configuración y datos

Todo en `%APPDATA%\obs-studio\plugin_config\schnusky-plugin-manager\`:

- `settings.json`: chequeo diario sí/no, token de GitHub, canal por plugin, plugins ignorados.
- `sources.json`: mapeo módulo → fuente.
- `cache.json`: respuestas de GitHub/catálogo con ETag y fecha.
- `staging\`, `backups\`, `apply-result.json`.

## 11. Seguridad

- Solo HTTPS. Sin ejecutar nada descargado salvo `.msi`/`.exe` con confirmación explícita.
- Se muestra el firmante si lo hay; si un plugin estaba firmado y la versión nueva no, se avisa.
- Verificación opcional de atestación de GitHub (`attestation.json`) cuando el release la trae (Background Removal, Live Background Removal Lite).
- No se envía nada del usuario: solo GETs públicos a GitHub y al catálogo.

## 12. Hitos

1. **H1 – Inventario y salud** (solo lectura): tabla, origen, versión instalada (sección 6), pestaña Salud. Sin red.
2. **H2 – Chequeo de versiones**: GitHub + catálogo + foro, regla de segunda fuente, canales, caché/ETag, `sources.json` editable, exportar `plugins.json`.
3. **H3 – Instalar/actualizar**: staging, aplicador al cerrar OBS, respaldos, vuelta atrás, MSI, lista de archivos, modo rescate, importar `plugins.json`.
4. **H4 – Arreglos de salud** (hecho 2026-12-18): mover legado y los ~80 plugins de terceros de `Program Files` a ProgramData, quitar duplicados y restos, con respaldo.
5. **H5 – Plugins nuevos y fuentes propias** (programado 2026-12-21 en 5 partes; publicado en 0.2.0 y probado en OBS ese día: `stream-notify` instalado desde "Nuevos", con la descarga del foro redirigida a GitHub y la versión de OBS leída del binario; el aplicador se probó el 2026-12-25 con instaladores simulados: se abren una sola vez, aunque se cancelen; el 2026-12-27 se probó con uno real, Flip Clock, desde "Nuevos" hasta la confirmación; falta dejar que uno real se abra al cerrar OBS): pestaña "Nuevos" (sección 9c), revisión de la versión de OBS en el binario para instalar y actualizar, y tabla propia módulo → fuente para depender menos del catálogo de StreamUP (hoy 72 de 112 plugins encuentran su fuente solo por él).
6. **H6 – Leer el catálogo propio** (programado 2026-12-22; probado en el OBS portátil: con el catálogo vivo, 34 plugins en 8 s y sin peticiones a GitHub; en modo directo forzado, 33 s y 24 peticiones, mismos resultados salvo Background Removal, donde el catálogo acierta 2.1.0 y el directo se queda en el 1.4.1 del foro). Notas de la implementación:
   - Con el catálogo vivo no se piden StreamUP ni la lista `last_update` del foro; StreamUP solo si algún plugin no está en el catálogo ni tiene repo propio o asignado. "Nuevos" sigue leyendo el foro (desde la 0.3.3, esa misma lista `last_update`, una vez al día).
   - Se revisa directo (GitHub o foro) si el manifest o el `sources.json` del usuario dan otro repo que el catálogo, o si la última versión pide un OBS más nuevo (hay que buscar el release que sí sirve).
   - Regla de origen: el actualizador arma las descargas desde el repo o la página del foro (API de releases, `resources/<id>/download`), nunca desde URLs del catálogo. Lo que se protege es esa fuente: si la del catálogo de la red no es la de la copia incluida, la fila lo dice, "Actualizar todo" la salta y al instalar se pide confirmación con el antes y el después.
   - El administrador desactualizado y el aviso de `retire` van en un aviso fijo sobre la tabla (con botón "Actualizar"), no como fila: la tabla se ordena por columnas.
   - Copia incluida: la baja CMake al configurar (`data/catalog.json`, ignorada en git): siempre en el CI, que falla si no se puede; en local solo si falta.
   - Ajuste "Forzar modo directo" en Ajustes; arriba a la derecha, junto a las pestañas, la fecha y la edad de la lista de plugins en uso (la del catálogo, o la de la copia incluida si no se pudo leer); la barra de estado avisa cuando se usó el modo directo.

   Plan original: repo aparte `schnusky-plugin-catalog`, cuya Action publica cada 6 h un `v1/catalog.json` con la última versión de cada plugin, llave por ID del foro (`forum:913`) y el módulo como dato (`modules: ["move-transition"]`). El plugin lo lee con ETag, usa el modo directo actual si tiene más de 48 h o falla, empaqueta una copia al compilar (reemplaza `data/sources.json`, que se muda allá), pone al administrador fijo arriba si está viejo y avisa si el catálogo trae `retire`. Detalle en la SPEC de ese repo, sección 9. Va después de que el catálogo lleve unos días sin fallas.

Al terminar H2 se puede desactivar StreamUP y medir el arranque contra el log de hoy (hueco de ~37 s).

## 13. Trabajo previo en nuestros repos

Agregar `data/manifest.json` a los 18 repos, **generado por CMake desde `buildspec.json`** para que la versión nunca quede desfasada (`configure_file` de `data/manifest.json.in`). Con eso aparecen con nombre y versión en el administrador de OBS y este plugin los resuelve sin mapeo.

## 14. Decisiones (2026-12-16, aprobadas por el usuario)

1. Nombre: **Schnusky Plugin Manager**, módulo `schnusky-plugin-manager`.
2. Chequeo diario en segundo plano **activado por defecto** (2 min después de cargar, hilo propio); se puede apagar.
3. Si la versión instalada es beta, se siguen las betas de ese plugin.
4. Plugins de terceros en formato legado: **solo avisar**, no moverlos (su instalador los volvería a poner en `bin\64bit`).
5. Repo público desde el principio, como los demás Schnusky.

6. El foro de OBS es fuente de versiones (sección 7.4) y corrige al catálogo de StreamUP.
7. "Actualización disponible" requiere segunda fuente (sección 7).
8. Exportar/importar la lista de plugins (sección 9b) y modo rescate en el aplicador (sección 9.8).
9. Descartado de la plática con ChatGPT: CLI propia, SQLite, tienda o descubrimiento de plugins nuevos en la v1, y app independiente en lugar de plugin (el modo rescate cubre el caso de OBS que no arranca).

10. (2026-12-21) Descubrir plugins nuevos sí, como H5: solo del foro de OBS (aprobados: menos riesgo, nunca cero), un clic por plugin, `.exe` permitidos con confirmación, y validar que el archivo sea para la versión de OBS en uso.

Sección 13 hecha el mismo día: `cmake/manifest.json.in` + `configure_file`/`target_add_resource` en los 18 repos.
