# Crédito en la intro

Entre el logotipo de SEGA y el título, sobre negro, sale una línea durante 2 segundos: «Port para R36H: MatyMeatBoy» (en los cinco idiomas del juego). Cualquier botón la pasa. No atribuye el juego ni la decompilación, y no tapa ninguna pantalla del cartucho.

## Quitarlo sin recompilar

En `ports/shiningsource/user/shiningsource.ini`: `credito_intro=0`. Con `1` vuelve. El lanzador añade la clave una sola vez, si no está; sin ella no hay crédito (así quedan las demás plataformas).

## Qué cambió

- `runtime/core/credit.c`: el ajuste, los 120 cuadros, el texto y su fundido.
- `runtime/core/frame.c`, `runtime/include/shiningsource/runtime.h`, `runtime/win32/plat_sdl.c`: pasar la línea a la pantalla y dibujarla.
- `games/ss2/port/patches.json`: la espera, antes de la pregunta del idioma. La escena del planeta se sigue saltando con idioma guardado.
- `tools/tests/test_intro_credit.c`: la prueba.
- El lanzador de la R36H (`ShiningSource.sh` del paquete).

No se cambió ninguna imagen ni texto del juego.

## Volver atrás del todo

`git revert` del commit que añade este archivo (sólo contiene esto) y el lanzador anterior: SHA-256 `f176c35e264c5833cbab3f4df321f9f6b7c673ce2801fe8dcd81f44929cf89bf`, guardado en el PC con el paquete completo anterior (`2e3752e051e172be194ac8c06457685fec0a9519e75de0f95bfaac113016fef4`).
