# Pruebas / Testing

[Español](#español) · [English](#english)

---

## Español

Cómo se prueba **Schnusky Plugin Manager** antes de publicar una versión. Las herramientas y los detalles de cada revisión están en [Schnusky Plugin Tools](https://github.com/hjmeneses/schnusky-plugin-tools).

### 1. Mientras desarrollas

- Formato: clang-format 19.1.1 y gersemi, las mismas versiones que revisa el CI.
- Prueba visual en un OBS portátil aparte: copiar a mano la DLL y `data/`, y comprobar que la DLL sea del commit actual antes de reportar un bug. Nunca en el OBS de uso diario sin cerrarlo antes.

### 2. Antes de subir: gates
El hook `pre-push` corre `plugin-gates.ps1`; si algo falla, el push no sale (`git push --no-verify` para saltarlo).
- **CI y empaquetado:** el Ubuntu del build coincide con el que se empaqueta, `macos-26`, `AUTOMOC_COMPILER_PREDEFINES OFF` si usa Qt, scripts 100755 y `run-*` como symlinks, correo en `buildspec.json`, tags y versión, imágenes del README en git.

### 3. CI
Cada push compila Windows x64, macOS universal y Ubuntu 26.04, y revisa el formato. Si macOS sale *cancelled* sin pasos fallidos, es falta de runners de GitHub: relanzar con `gh run rerun <id> --failed`.

### 4. Prueba de humo en Linux
`plugin-smoke-wsl.ps1 .` baja el paquete de Ubuntu que el CI compiló para el commit actual, lo instala en un OBS 33 de WSL y revisa: cada filtro/fuente se registra, se crea y dibuja; OBS cierra solo en menos de 20 s; no agrega fugas de memoria.

### 5. macOS
Sin prueba en ejecución: solo compila en el CI. Revisar a mano en una Mac cuando cambie algo de interfaz o de gráficos.

### 6. Versión nueva
1. Subir `version` en `buildspec.json`.
2. Gates, CI en verde y prueba de humo en Linux.
3. Prueba visual en el OBS portátil.
4. Tag `X.Y.Z`: el CI crea el release con `.zip`, `.pkg`, `.deb` y el código fuente.
5. Notas bilingües en el release.

### Lo propio de este plugin
**Prueba de humo:**
- No registra filtros ni fuentes (solo agrega una entrada en Herramientas): la prueba de humo revisa que cargue, cierre bien y no deje fugas.

---

## English

How **Schnusky Plugin Manager** is tested before a release. The tools and the details of each check live in [Schnusky Plugin Tools](https://github.com/hjmeneses/schnusky-plugin-tools).

### 1. While developing

- Formatting: clang-format 19.1.1 and gersemi, the same versions CI checks.
- Visual test in a separate portable OBS: copy the DLL and `data/` by hand, and make sure the DLL is from the current commit before reporting a bug. Never in the everyday OBS without closing it first.

### 2. Before pushing: gates
The `pre-push` hook runs `plugin-gates.ps1`; if anything fails, the push is blocked (`git push --no-verify` to skip).
- **CI and packaging:** the build's Ubuntu matches the packaged one, `macos-26`, `AUTOMOC_COMPILER_PREDEFINES OFF` with Qt, scripts 100755 and `run-*` as symlinks, an email in `buildspec.json`, tags and version, README images tracked.

### 3. CI
Every push builds Windows x64, macOS universal and Ubuntu 26.04, and checks formatting. If macOS ends *cancelled* with no failed step, GitHub ran out of runners: rerun with `gh run rerun <id> --failed`.

### 4. Linux smoke test
`plugin-smoke-wsl.ps1 .` downloads the Ubuntu package CI built for the current commit, installs it in a WSL OBS 33 and checks: every filter/source registers, can be created and draws; OBS quits on its own within 20 s; no extra memory leaks.

### 5. macOS
No runtime test: it only builds in CI. Check by hand on a Mac when UI or graphics code changes.

### 6. New release
1. Bump `version` in `buildspec.json`.
2. Gates, green CI and the Linux smoke test.
3. Visual test in the portable OBS.
4. Tag `X.Y.Z`: CI creates the release with `.zip`, `.pkg`, `.deb` and the source.
5. Bilingual release notes.

### Specific to this plugin
**Smoke test:**
- It registers no filters or sources (it only adds a Tools menu entry): the smoke test checks that it loads, quits cleanly and leaks nothing.
