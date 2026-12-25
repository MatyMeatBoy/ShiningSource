# Crédito en la portada

«R36S Port by MatyMeatBoy», en inglés en todos los idiomas, quieto debajo de la imagen del cartucho mientras se ve el título. Es parte del borde de la portada (`assets/launcher/title-flat.png`), así que entra y sale con su fundido. No tapa el logotipo, PRESS START, el menú ni el texto de SEGA en ninguno de los cinco idiomas.

El cartel de 2 segundos sobre negro (`runtime/core/credit.c`) queda apagado por el lanzador de la R36H (`SS_CREDITO_INTRO=0`) y se retira del código en la próxima versión.

## Quitarlo sin recompilar

En `ports/shiningsource/user/shiningsource.ini`: `credito_intro=0`. Con `1` vuelve. Con `0`, el lanzador da al juego la portada sin la línea (`title-flat-plain.png`), sin cambiar los archivos instalados.

## Cómo se hace

La imagen con la línea se genera al empaquetar para la R36H, con la letra leída de la ROM del usuario. No está en este repositorio.
