# M10 — Extras (Emancipation-Shell)

Estado: completo. M1–M10 implementados y verificados en la VM de pruebas.

## Componentes
- Hotkeys: `src/hotkeys/hotkeys.c`, `include/hotkeys/hotkeys.h`.
  En Wayland los atajos globales los captura el compositor (niri) y se enrutan al
  shell por IPC (`emancipation-shell <accion>`). Dentro del shell, el CC expone
  atajos (`@lock`, `@launcher`, `@screen_off`, `@network`, `@bluetooth`, ...) y
  los paneles manejan teclado (flechas, Enter, Esc) con foco EXCLUSIVE.
- Plugins: registro modular en `src/plugins/plugin.c`, `include/plugins/plugin.h`
  (sin dlopen; ampliable a `.so`). Aislado del núcleo: si un plugin no inicializa
  se omite y el shell sigue.
- Memory: este archivo.

## Plugin API
```c
struct plugin {
  const char *name;
  int (*init)(void *ctx);
  void (*fini)(void);
};
```

Funciones: `plugin_registry_init`, `plugin_registry_fini`, `plugin_register`,
`plugin_init_all`, `plugin_fini_all`.

## Notas
- Sin dependencias nuevas.
- WiFi/Bluetooth se gestionan vía `nmcli` / `bluetoothctl` (NetworkManager, BlueZ).
- Bloqueo de pantalla desactivable con `[lock] enabled` (IPC: `lock enable|disable|toggle`).
- Tarjeta del clima del CC: filas medidas sin solapes (temp, condición+extra, luna).

## Wallpaper picker (launcher)
- Modo dedicado con prefijos: `wall`, `wallpaper`, `wp`, `fondo` (+ `:` o espacio
  y filtro opcional, p. ej. `wp:dusk`, `fondo sol`). En ese modo la búsqueda es
  exclusiva de wallpapers (máx. 12 resultados, orden alfabético).
- Miniaturas reales por fila (stb_image, 44x26, caché LRU de 24) y panel de
  previsualización 176x132 del elemento seleccionado.
- Directorios: `[wallpaper] dir`, `~/Pictures/Wallpapers`, `~/Pictures`,
  `~/Wallpapers`, `/usr/share/wallpapers`, `/usr/share/backgrounds` (recursivo 1
  nivel, sin rutas duplicadas).
- Al seleccionar se aplica al instante y se persiste `path` + `enabled = true`
  en `config.toml`. `wallpaper_set_path` activa la capa si estaba deshabilitada.
- `wallpaper.enabled` por defecto ahora es `true` (antes `false` y un config sin
  la clave dejaba el escritorio sin fondo).


## Barra compatible con Kanso Shell (paridad Fase 1)
- `[bar]` acepta `design` (`clasico`/`noctalia`/`isla`), `position`
  (`top`/`bottom`), `scale` (80-160 %), `autohide`, `glass` (30-100), `margin`,
  `radius`, `show_background` y `verbose`.
- Si `config.toml` no declara `start`/`center`/`end`, el conjunto de módulos se
  deriva del diseño con `bar_apply_design_defaults()`.
- Render en `src/bar/bar.c`: `clasico` plano, `noctalia` flotante redondeado,
  `isla` con cápsulas separadas (inicio, reloj, indicadores); el fondo es
  transparente y respeta `glass` (ARGB sobre el wallpaper).
- Módulos nuevos/alias: `active_window`/`activeWindow`, `temp`, `notifications`,
  `power`, `clock_island`/`clockIsland`, `island`, `menu`, `systray`,
  `windowlist`, `configDock`.
- `temp` lee `/sys/class/thermal` (prefiere x86_pkg_temp/cpu-thermal) y se
  muestra solo si hay sensor.
- Auto-hide: `surface_mgr` reduce la superficie a una franja de 4 px con zona
  exclusiva 0 y la expande al pasar el puntero por el borde.
- `position=bottom` ancla la capa abajo; `margin` añade el borde flotante.
- Hits: `BAR_HIT_POWER`, `BAR_HIT_NOTIFICATIONS`, `BAR_HIT_WINDOWLIST`.

## Anclaje de popups y control de barra por IPC (Fase 2)
- `panel_set_bar_anchor()` recoloca un panel ya visible bajo el módulo pulsado
  (ancla TOP/BOTTOM|LEFT con margen calculado y recortado al monitor). En
  `surface_mgr_pointer_click()` se aplica a centro de control, red, Bluetooth,
  reloj/fecha y notificaciones cuando el panel se acaba de abrir.
- Launcher, menú de energía y switcher siguen centrados (no se re-anclan).
- Cambiar de módulo con un popup abierto es un solo clic: el panel saliente se
  oculta y el nuevo se abre/ancla en la misma pulsación. `panel.origin_hit`
  recuerda qué módulo abrió cada panel para que un segundo clic en el mismo
  módulo lo cierre en vez de reabrirlo.
- Comandos IPC nuevos: `bar` (estado), `bar design <clasico|noctalia|isla|next|prev>`,
  `bar position <top|bottom|toggle>`, `bar scale <80-160>`, `bar glass <30-100>`,
  `bar margin <px>`, `bar radius <px>`, `bar autohide [on|off]`,
  `bar background [on|off]`. Escriben en `config.toml` y fuerzan recarga.
- Dock rápido de Config (`configDock`, paridad con `ConfigDockPopup.qml`):
  cápsula "Ajustes" en la barra; abre un panel horizontal de 320×100 con
  Atajos / Ajustes / Fondo. Se ancla bajo el módulo y admite teclado
  (Izq/Der/Enter/Esc) y ratón.
- Visor de atajos (`keybinds_panel.c`): lee `~/.config/niri/config.kdl`,
  extrae el bloque `binds` y agrupa por `// @category`/`// @title`; si no hay
  anotaciones lista todos los binds. Búsqueda incremental, scroll y Esc.
- Acciones del dock: Atajos abre el visor, Ajustes abre el centro de control
  en su pestaña Ajustes y Fondo abre el launcher en modo `wallpaper`.
- IPC nuevos: `config-dock [toggle]`, `keybinds [toggle]`, `settings`.
- El módulo `config` dibuja el engranaje de Kanso y abre Ajustes; los
  paneles Launcher/Atajos no se re-anclan bajo la barra (quedan centrados).
- Con `autohide` activo, `surface_mgr_sync_bar_reveal()` mantiene la barra
  desplegada mientras haya un panel abierto y la repliega al cerrarlo si el
  puntero ya no está sobre ella (se llama cada iteración del bucle de eventos).
- Pestaña Ajustes del centro de control ampliada con filas de barra: diseño,
  posición, escala, opacidad, margen flotante, radio y autohide (además de
  altura/padding/separación/fuente ya existentes). Escriben vía
  `config_write_bar_*` y el watcher recarga en caliente.

## Compilación local sin root (Fedora)
No hace falta instalar paquetes: se descargan los RPM de desarrollo y se
extraen en un sysroot temporal.
- `dnf download --resolve --destdir /tmp/opencode/rpms --forcearch=x86_64 cairo-devel pango-devel dbus-devel glib2-devel libX11-devel libxcb-devel zlib-ng-compat-devel`
- Extraer solo los `.x86_64.rpm` con `rpm2cpio | cpio -idm` en `/tmp/opencode/sysroot`.
- Reescribir `prefix=/usr` → `prefix=/tmp/opencode/sysroot/usr` en los `.pc`.
- Repuntar los symlinks `.so` rotos a `/usr/lib64/<soname>` (las libs de
  ejecución ya están en el sistema).
- Compilar con `PKG_CONFIG_PATH=/tmp/opencode/sysroot/usr/lib64/pkgconfig:/tmp/opencode/sysroot/usr/share/pkgconfig meson setup build . && meson compile -C build`.
- Verificado: los 80 objetos compilan y enlazan (`build/emancipation-shell`).
