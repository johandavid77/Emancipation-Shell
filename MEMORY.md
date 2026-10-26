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
