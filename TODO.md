# TODO

Nuevas implementaciones para Rhodesia. Los nombres de módulos y funciones son propuestos.

- **Tamaño:** S (chico), M (mediano), L (grande). Es relativo entre ítems.
- **Dep.:** dependencia externa nueva. `-` significa que no necesita ninguna.

## Archivos y sistema

| Hecho | #   | Implementación | Alcance | Tamaño | Dep. |
|-------|-----|----------------|---------|--------|------|
| [x] | 1 | Directorios (`fs`) | `mkdir`, `listdir`, `walk`, `glob`, `rmdir`, `rename`, `copy` | S | - (`std::filesystem`) |
| [x] | 2 | Rutas (en `fs`) | `join`, `basename`, `dirname`, `ext`, `abs` portables entre Windows y Linux | S | - (`std::filesystem`) |
| [x] | 3 | Archivos binarios | `io.read_bytes`, `io.write_bytes` sobre el tipo `byte` | S | - |
| [x] | 4 | Compresión (`zip`) | Leer y escribir `.zip` y `.gz` | M | zlib |
| [ ] | 5 | Subprocesos | `os.run(cmd, args)` con código de salida, stdout y stderr | M | - |
| [ ] | 6 | Archivos temporales y entorno | `fs.temp_file`, `fs.temp_dir`, `os.set_env`, carga de `.env` | S | - |
| [x] | 7 | Metadatos y permisos | `fs.stat`, `is_file`, `is_dir`, fecha de modificación, permisos, enlaces simbólicos | S | - (`std::filesystem`) |
| [x] | 8 | Escritura segura | `fs.write_atomic` y bloqueo de archivos entre procesos (`fs.lock`) | M | - |
| [ ] | 9 | Observar cambios | `fs.watch(path, callback)` al crear, modificar o borrar | M | - |
| [ ] | 10 | Archivos mapeados en memoria | Acceso a archivos grandes sin cargarlos completos | M | - |
| [ ] | 11 | Archivos `.tar` | Empaquetar y extraer `.tar` y `.tar.gz`. El `.gz` requiere #4 | S | - |
| [ ] | 12 | Codificaciones de texto | Leer y escribir UTF-8 con BOM, UTF-16 y Latin-1 | M | - |
| [ ] | 13 | Procesos en segundo plano | `os.spawn` con pipes, `wait`, `kill`. Extiende #5 | M | - |
| [ ] | 14 | Señales | Capturar Ctrl+C y `SIGTERM` para cerrar ordenadamente | S | - |
| [ ] | 15 | Información del sistema | `os.cwd`, `os.chdir`, carpeta del usuario, plataforma, CPUs, memoria, disco libre | S | - |
| [ ] | 16 | Terminal | Escritura a `stderr`, colores, ancho de consola, entrada de contraseñas | S | - |

## Formatos de datos

| Hecho | #   | Implementación | Alcance | Tamaño | Dep. |
|-------|-----|----------------|---------|--------|------|
| [ ] | 17 | JSON por archivo y JSON Lines | `json.load`, `json.dump`, lectura línea a línea de `.jsonl` | S | - |
| [ ] | 18 | TOML | `toml.parse`, `toml.stringify` | M | - |
| [ ] | 19 | YAML (subconjunto) | Mapas, listas y escalares para archivos de configuración | M | - |
| [ ] | 20 | XML y HTML | Parseo y búsqueda por etiqueta y atributo | M | - |
| [ ] | 21 | Excel (`.xlsx`) | `flash.read_excel`, `flash.write_excel`. Requiere #4 y #20 | L | - |
| [ ] | 22 | Parquet | `flash.read_parquet`, `flash.write_parquet` | L | Apache Arrow (pesada, opcional) |

## Bases de datos

| Hecho | #   | Implementación | Alcance | Tamaño | Dep. |
|-------|-----|----------------|---------|--------|------|
| [ ] | 23 | SQL a DataFrame | `flash.read_sql`, `flash.to_sql` sobre `sqlite` | S | - |
| [ ] | 24 | Interfaz común (`db`) | `db.connect(url)` con la misma API que `sqlite` | M | - |
| [ ] | 25 | PostgreSQL | Consultas parametrizadas y transacciones. Requiere #24 | M | libpq |
| [ ] | 26 | MySQL / MariaDB | Igual que #25 | M | libmariadb |
| [ ] | 27 | ODBC | SQL Server, Oracle y otros motores con driver ODBC | M | ODBC del sistema |
| [ ] | 28 | Redis | Cliente RESP escrito en Rhodesia sobre `net` | S | - |

## Red e integraciones

| Hecho | #   | Implementación | Alcance | Tamaño | Dep. |
|-------|-----|----------------|---------|--------|------|
| [ ] | 29 | HTTPS / TLS | `net.http_*` y sockets cifrados | L | OpenSSL |
| [ ] | 30 | WebSocket | Cliente y servidor, integrable con RabbitAPI | M | - |
| [ ] | 31 | Correo (SMTP) | Envío con adjuntos. Requiere #29 y #34 | M | - |
| [ ] | 32 | Almacenamiento S3 | Subir, bajar y listar objetos. Requiere #29 y #33 | M | - |
| [ ] | 33 | Criptografía (`crypto`) | SHA-256, HMAC, bytes aleatorios seguros, UUID | M | OpenSSL (la de #29) |
| [ ] | 34 | Codificación | Base64 y hexadecimal | S | - |
| [ ] | 35 | MQTT | Publicar y suscribirse, para IoT | M | - |

## Ejecución y herramientas

| Hecho | #   | Implementación | Alcance | Tamaño | Dep. |
|-------|-----|----------------|---------|--------|------|
| [ ] | 36 | Sincronización entre hilos | `thread.lock`, `thread.queue` | M | - |
| [ ] | 37 | Logging (`log`) | Niveles, formato y salida a archivo | S | - |
| [ ] | 38 | Argumentos de CLI (`cli`) | Flags, opciones y ayuda automática sobre `os.args` | S | - |
| [ ] | 39 | Tests (`rhodesia test`) | `assert`, descubrimiento de archivos y resumen de fallos | M | - |
| [ ] | 40 | Extensiones nativas (FFI) | Cargar funciones de `.dll` y `.so` | L | - |

## Orden sugerido

1. **Base sin dependencias:** 15, 34, 37, 38.
2. **Datos:** 23, 17, 24, 28.
3. **Integraciones:** 29, 33, y con eso 31 y 32.
4. **Resto:** según demanda.
