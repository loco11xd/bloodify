# BLOODIFY

Spotify y la música de tu equipo en una aplicación ligera para Windows, pensada para dejarla abierta mientras juegas.

![Pantalla de inicio de BLOODIFY con datos de ejemplo](docs/captura.png)

## Instalar

**[Descargar BLOODIFY-Instalador.exe](https://github.com/loco11xd/bloodify/releases/latest/download/BLOODIFY-Instalador.exe)**

Para Windows 10 u 11 de 64 bits. Se instala solo para tu usuario, sin permisos de administrador.

Al abrirlo, Windows puede mostrar «Windows protegió su PC», porque el instalador no lleva una firma de pago. Si lo has descargado de esta página, pulsa «Más información» y «Ejecutar de todas formas». Para actualizar, descarga el instalador nuevo y ábrelo: conserva tus ajustes. Para quitarla, usa «Aplicaciones instaladas» en la configuración de Windows.

## Conectar Spotify

Hace falta una cuenta **Premium**, y la primera vez lleva unos cuantos pasos. Cada persona usa sus propias claves, y BLOODIFY guía los pasos desde Ajustes. Para escuchar solo la música de tu equipo no hace falta nada de esto.

1. Entra en <https://developer.spotify.com/dashboard> y crea una aplicación. Marca «Web API».
2. En «Redirect URI» pon exactamente `http://127.0.0.1:43821/callback`.
3. Copia el «Client ID» en los ajustes de BLOODIFY y pulsa «Conectar». El «Client secret» no se usa.

### Sonido en este equipo

El sonido de Spotify lo pone [Soloist](https://developer.spotify.com/documentation/soloist), el reproductor oficial de Spotify sin interfaz ni navegador. BLOODIFY lo arranca oculto y lo cierra al salir. Los ajustes guían estos pasos:

1. Descarga la versión de Windows desde la página de Spotify y guarda `soloist.exe` en `%USERPROFILE%\.bloodify\soloist`. Spotify no permite repartirlo con otras aplicaciones.
2. Crea tu clave en <https://developer.spotify.com/dashboard/soloist> y pégala en la ventana que abre «Guardar la clave». Es personal: no la compartas.
3. Una sola vez, elige BLOODIFY en la lista de dispositivos de la app de Spotify, en este equipo o en un móvil de la misma red.

Cada versión de Soloist caduca a los 90 días. BLOODIFY avisa cuando hay que cambiarla.

La API oficial no permite ver las canciones de las playlists creadas por Spotify, ni descargar, ni ecualizar su sonido.

## Letra animada

En la pantalla de la letra, el botón ⇄ cambia entre la letra normal y la animada: cada verso se escribe palabra a palabra, con los colores de la carátula, y una cámara lo sigue. Hace falta una letra sincronizada; si no la hay, o si usa una escritura que no se puede dibujar suelta, como el árabe, se ve la normal. Mientras se mueve usa entre un 5 y un 9 % de un núcleo; en pausa o minimizada, nada.

## Controles de Windows

Lo que suena en este equipo, de Spotify o local, aparece en el panel de volumen de Windows con su carátula. Las teclas multimedia funcionan, también con BLOODIFY minimizada, y otros programas pueden saber qué suena. Lo que suena en otro dispositivo de tu cuenta no se anuncia.

## Mientras juegas

Al minimizarla, o tras 15 segundos detrás de un juego a pantalla completa, BLOODIFY cierra toda su parte gráfica y deja un botón ligero en la barra de tareas. La música sigue. Al volver, se abre donde estaba. Detrás de otra ventana solo dibuja una vez por segundo.

## Compilar

Hacen falta Blood 0.0.28, LLVM y Visual Studio Build Tools con el SDK de Windows. Desde esta carpeta:

```powershell
blood build bloodify.main -o "$PWD\BLOODIFY.exe"
```

La ruta de salida debe ser completa: con una relativa, Blood 0.0.28 falla al enlazar en Windows. Para comprobar los cambios: `blood check` y `blood test`.

Para crear el instalador, que queda en `instalador\salida` y funciona en cualquier PC de 64 bits:

```powershell
powershell -ExecutionPolicy Bypass -File instalador\crear.ps1
```

## Archivos

| Archivo | Contenido |
|---|---|
| `main.blood` | Ventana, bucle principal, red, escaneo, carátulas y guardado |
| `app.blood` | Estado y acciones |
| `view.blood`, `kit.blood` | Pantallas, y colores y piezas comunes |
| `spotify.blood` | Peticiones y respuestas de la API, e inicio de sesión PKCE |
| `online.blood` | Estado de la cuenta: envíos, errores, límites y reproductor |
| `queue.blood` | Cola local, aleatorio y repetición |
| `library.blood` | Canciones, playlists, favoritas y letras `.lrc` |
| `collage.blood`, `native/letters_win.c` | Letra animada: tiempos, colocación y cámara, y las letras en triángulos |
| `tones.blood` | Colores de la letra animada a partir de la carátula |
| `eq.blood` | Ecualizador de 6 bandas |
| `audio.blood`, `native/bloodify_win.c` | Audio, etiquetas y diálogos de Windows |
| `net.blood`, `native/net_win.c` | HTTPS, imágenes, vuelta del navegador y cifrado de Windows |
| `media.blood`, `native/media_win.c` | Canción, posición y botones para los controles multimedia de Windows |
| `native/player_win.c` | Arranque, avisos y cierre de Soloist |
| `native/window_win.c` | Icono, si la ventana está a la vista, y el relevo ligero mientras descansa |
| `fuentes/` | Fuentes de la letra animada; van junto al ejecutable |
| `instalador/` | Instalador, desinstalador y el script que los crea |

## Datos y privacidad

Todo se guarda en `%USERPROFILE%\.bloodify`: la biblioteca en `biblioteca.json` y el permiso de Spotify en `sesion.bin`, cifrado para tu usuario de Windows. «Desconectar» lo borra. BLOODIFY nunca modifica los archivos de música.

Al abrir la letra de una canción de Spotify, su título, artista, álbum y duración se envían a [lrclib.net](https://lrclib.net) para buscarla. BLOODIFY no envía nada más a terceros.

Soloist guarda su clave, su sesión y hasta 500 MB de caché en `%USERPROFILE%\.bloodify\soloist`. Si se cierra por un error, puede enviar un informe de fallo a Spotify.

Variables para pruebas: `BLOODIFY_HOME` cambia la carpeta de datos, `BLOODIFY_CAPTURA` guarda una imagen de la ventana y `BLOODIFY_API` usa un servidor de este mismo equipo en lugar de Spotify.

## Créditos

Escrita en [Blood](https://github.com/anomalyco/blood) 0.0.28. La interfaz y las reglas de reproducción son una traducción de [Mystify](https://github.com/Angelydapeely56/Mystify), con licencia MIT. Las licencias completas están en `NOTICE.md`.

BLOODIFY es un proyecto independiente, sin relación con Spotify AB.
