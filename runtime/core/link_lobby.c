/* Game Link's presentation uses the save menu's original sprites and font from the loaded cartridge. */
#include "shiningsource/runtime.h"
#include "shiningsource/language.h"

#include <stdio.h>
#include <string.h>

enum {
    ROM_SIZE = 0x1000000, ARCHIVE = 0x518938, CLASS_TABLE = 0x479140,
    CLASS_SIZE = 0x58, CLASSES = 9, FONT_CELL = 128, FONT_GLYPHS = 256
};

struct canvas {
    uint32_t *pixels;
    const uint8_t *font;
    int width;
    enum ss_game_language language;
};

enum room_page { ROOM_CLOSED, ROOM_LIST, ROOM_NAME, ROOM_CONNECTING, ROOM_UNAVAILABLE, ROOM_IN_GAME, ROOM_UPDATE };
static const char room_keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -";
static struct {
    enum room_page page;
    int position, pages, count, key, title_length;
    char title[SS_LOBBY_TITLE_MAX + 1];
    uint32_t cursors[128], next;
    struct ss_lobby_room rooms[SS_LOBBY_PAGE_SIZE];
} room_menu;

void sub_080003F0(void);        /* yield to the game scheduler for one frame */

static void browse_current_page(void)
{
    room_menu.page = ROOM_LIST;
    room_menu.position = 0;
    room_menu.count = -1;
    ss_net_lobby_page(room_menu.cursors[room_menu.pages]);
}

static void refresh_room_list(void)
{
    char selected[SS_ROOM_CODE_CAPACITY] = {0};
    if (room_menu.position > 0 && room_menu.position <= room_menu.count)
        memcpy(selected, room_menu.rooms[room_menu.position - 1].id, sizeof selected);
    room_menu.count = ss_net_lobby_list(room_menu.rooms, &room_menu.next);
    room_menu.position = 0;
    for (int i = 0; selected[0] && i < room_menu.count; ++i)
        if (!memcmp(selected, room_menu.rooms[i].id, sizeof selected))
            room_menu.position = i + 1;
}

int ss_link_room_select(void)
{
    enum { A = 1, B = 2, START = 8, RIGHT = 16, LEFT = 32, UP = 64, DOWN = 128, L = 512 };
    room_menu.pages = 0;
    room_menu.cursors[0] = 0;
    browse_current_page();
    for (;;) {
        sub_080003F0();
        uint16_t pressed = *(const uint16_t *)(uintptr_t)0x03001324;
        uint16_t move = *(const uint16_t *)(uintptr_t)0x03001308;
        switch (room_menu.page) {
        case ROOM_LIST:
            if (pressed & B) {
                ss_net_lobby_stop();
                room_menu.page = ROOM_CLOSED;
                return 0;
            }
            /* A must act on the row that was actually drawn this frame. */
            if (pressed & A && room_menu.count >= 0) {
                if (room_menu.position) {
                    const char *id = room_menu.rooms[room_menu.position - 1].id;
                    room_menu.page = ss_net_lobby_enter(id, NULL) ? ROOM_CONNECTING : ROOM_UNAVAILABLE;
                } else {
                    room_menu.key = 0;
                    room_menu.title_length = 0;
                    room_menu.title[0] = '\0';
                    room_menu.page = ROOM_NAME;
                }
                break;
            }
            refresh_room_list();
            if ((move & UP) && room_menu.position > 0)
                room_menu.position--;
            if ((move & DOWN) && room_menu.position < room_menu.count)
                room_menu.position++;
            if ((pressed & LEFT) && room_menu.pages > 0) {
                room_menu.pages--;
                browse_current_page();
            } else if ((pressed & RIGHT) && room_menu.next && room_menu.pages < 127) {
                room_menu.cursors[++room_menu.pages] = room_menu.next;
                browse_current_page();
            }
            break;
        case ROOM_NAME: {
            if (pressed & B) {
                browse_current_page();
                break;
            }
            const int columns = 8, rows = 5, total = sizeof room_keys - 1;
            int column = room_menu.key % columns, row = room_menu.key / columns;
            if (move & LEFT) column = (column + columns - 1) % columns;
            if (move & RIGHT) column = (column + 1) % columns;
            if (move & UP) row = (row + rows - 1) % rows;
            if (move & DOWN) row = (row + 1) % rows;
            room_menu.key = row * columns + column;
            if (room_menu.key >= total)
                room_menu.key = total - 1;
            if ((pressed & L) && room_menu.title_length > 0)
                room_menu.title[--room_menu.title_length] = '\0';
            if ((pressed & A) && room_menu.title_length < SS_LOBBY_TITLE_MAX &&
                (room_menu.title_length || room_keys[room_menu.key] != ' ')) {
                room_menu.title[room_menu.title_length++] = room_keys[room_menu.key];
                room_menu.title[room_menu.title_length] = '\0';
            }
            if (pressed & START)
                room_menu.page = ss_net_lobby_enter(NULL, room_menu.title) ? ROOM_CONNECTING : ROOM_UNAVAILABLE;
            break;
        }
        case ROOM_CONNECTING:
            if (!(pressed & B)) {
                int status = ss_net_room_status();
                if (status == SS_ROOM_READY) {
                    room_menu.page = ROOM_CLOSED;
                    return 1;
                }
                if (status == SS_ROOM_UNAVAILABLE)
                    room_menu.page = ROOM_UNAVAILABLE;
                else if (status == SS_ROOM_ACTIVE)
                    room_menu.page = ROOM_IN_GAME;
                else if (status == SS_ROOM_UPDATE)
                    room_menu.page = ROOM_UPDATE;
                break;
            }
            ss_net_room_cancel();
            browse_current_page();
            break;
        case ROOM_UNAVAILABLE:
        case ROOM_IN_GAME:
        case ROOM_UPDATE:
            if (pressed & B) {
                ss_net_room_cancel();
                browse_current_page();
            }
            break;
        default:
            return 0;
        }
    }
}

static unsigned read16(const uint8_t *data)
{
    return data[0] | (unsigned)data[1] << 8;
}

static uint32_t read32(const uint8_t *data)
{
    return read16(data) | (uint32_t)read16(data + 2) << 16;
}

static const uint8_t *rom_span(uint32_t start, uint32_t size)
{
    return start <= ROM_SIZE && size <= ROM_SIZE - start ? (const uint8_t *)(uintptr_t)SS_ROM + start : NULL;
}

static const uint8_t *from_offset(const uint8_t *base, uint32_t offset, uint32_t size)
{
    uint32_t start = (uint32_t)(base - rom_span(0, 0));
    return offset < ROM_SIZE && start <= ROM_SIZE - offset ? rom_span(start + offset, size) : NULL;
}

static const uint8_t *resource(unsigned category, unsigned index, unsigned size)
{
    const uint8_t *archive = rom_span(ARCHIVE, 48);
    const uint8_t *section = from_offset(archive, read32(archive + 8 + category * 4), 4);
    const uint8_t *offset = section ? from_offset(section, 4 + index * 4, 4) : NULL;
    return offset ? from_offset(section, read32(offset), size) : NULL;
}

static uint32_t rgb(unsigned red, unsigned green, unsigned blue)
{
    return 0xff000000u | red << 16 | green << 8 | blue;
}

static void box(const struct canvas *screen, int x, int y, int width, int height, uint32_t color)
{
    for (int row = y; row < y + height; row++)
        for (int col = x; col < x + width; col++)
            screen->pixels[row * screen->width + col] = color;
}

static void panel(const struct canvas *screen, int x, int y, int w, int h, uint32_t edge, uint32_t fill)
{
    box(screen, x + 2, y + 3, w, h, 0xff071016u);
    box(screen, x + 1, y, w - 2, h, edge);
    box(screen, x, y + 1, w, h - 2, edge);
    box(screen, x + 1, y + 1, w - 2, h - 2, 0xff0b2027u);
    box(screen, x + 2, y + 2, w - 4, h - 4, fill);
}

static const char *wording(const struct canvas *screen, const char *en, const char *fr, const char *de,
                           const char *it, const char *es)
{
    return ss_language_text(screen->language, en, fr, de, it, es);
}

static unsigned next_letter(const char **label)
{
    unsigned first = (unsigned char)*(*label)++;
    unsigned next = (unsigned char)**label;
    if ((first & 0xe0u) == 0xc0u && (next & 0xc0u) == 0x80u) {
        (*label)++;
        return ((first & 31) << 6) | (next & 63);
    }
    return first;
}

static const uint8_t *glyph(const struct canvas *screen, unsigned ch)
{
    /* cells 0x60 on, the small letters 0x20 further; then the sharp s */
    static const uint8_t accents[] = {0xc0, 0xc1, 0xc4, 0xc2, 0xc8, 0xc9, 0xcb, 0xca, 0xcc, 0xcd, 0xce, 0xcf,
                                      0xd2, 0xd3, 0xd6, 0xd4, 0xd9, 0xda, 0xdc, 0xdb, 0xc7, 0xd1};
    if (ch >= 'A' && ch <= 'Z')
        return screen->font + (ch - 'A') * FONT_CELL;
    if (ch >= 'a' && ch <= 'z')
        return screen->font + (ch - 'a' + 32) * FONT_CELL;
    if (ch >= '0' && ch <= '9')
        return screen->font + (ch - '0' + 64) * FONT_CELL;
    for (unsigned i = 0; i < sizeof accents; i++) {
        if (ch == accents[i])
            return screen->font + (0x60 + i) * FONT_CELL;
        if (ch == accents[i] + 0x20u)
            return screen->font + (0x80 + i) * FONT_CELL;
    }
    if (ch == 0xdf)
        return screen->font + 0x76 * FONT_CELL;
    if (ch == '/')
        return screen->font + 0x4a * FONT_CELL;
    if (ch == '\'')
        return screen->font + 0x1f * FONT_CELL;
    return NULL;
}

static unsigned nibble(const uint8_t *data, int x)
{
    return (data[x / 2] >> ((x & 1) * 4)) & 15;
}

static int glyph_edges(const uint8_t *cell, int *left, int *top, int *bottom)
{
    int first = 8, last = -1;
    *left = 0;
    if (!cell)
        return 4;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 8; x++)
            if (nibble(cell + y * 4, x)) {
                if (x < first) first = x;
                if (x > last) last = x;
                if (y < *top) *top = y;
                if (y > *bottom) *bottom = y;
            }
    *left = first;
    return last >= first ? last - first + 1 : 0;
}

static int text_columns(const struct canvas *screen, const char *label)
{
    int width = 0, left, top = 16, bottom = -1;
    while (*label) {
        unsigned letter = next_letter(&label);
        int columns = letter == '-' ? 5 : glyph_edges(glyph(screen, letter), &left, &top, &bottom);
        width += columns > 1 ? columns - 1 : columns;
    }
    return width + 1;
}

static void text(const struct canvas *screen, int center, int middle, const char *label, uint32_t color)
{
    int width = 0, right = 0, top = 16, bottom = -1;
    for (const char *ch = label; *ch;) {
        int left;
        unsigned letter = next_letter(&ch);
        const uint8_t *cell = glyph(screen, letter);
        int columns = glyph_edges(cell, &left, &top, &bottom);
        if (letter == '-') {
            columns = 5;
            if (top > 8) top = 8;
            if (bottom < 9) bottom = 9;
        }
        if ((cell && columns) || letter == '-')
            right = width + columns;
        width += columns > 1 ? columns - 1 : columns;
    }
    int x = center - right / 2, y = middle - (top + bottom) / 2;
    while (*label) {
        int left;
        unsigned letter = next_letter(&label);
        const uint8_t *cell = glyph(screen, letter);
        int columns = glyph_edges(cell, &left, &top, &bottom);
        if (letter == '-') {
            box(screen, x, y + 8, 5, 2, color);
            columns = 5;
        }
        if (cell)
            for (int row = 0; row < 16; row++)
                for (int col = 0; col < columns; col++) {
                    unsigned value = nibble(cell + row * 4, left + col);
                    if (value && (unsigned)(x + col) < (unsigned)screen->width &&
                        (unsigned)(y + row) < SS_SCREEN_H)
                        screen->pixels[(y + row) * screen->width + x + col] = value == 1 ? color : 0xff071016u;
                }
        x += columns > 1 ? columns - 1 : columns;    /* neighbouring glyphs share the original dark outline */
    }
}

static void background(const struct canvas *screen)
{
    int width = screen->width;
    for (int y = 0; y < SS_SCREEN_H; y++) {
        unsigned light = (unsigned)(80 - (y > 80 ? y - 80 : 80 - y));
        for (int x = 0; x < width; x++) {
            unsigned grain = ((unsigned)(x * 5 + y * 3) & 7) == 0 ? 3 : 0;
            screen->pixels[y * width + x] = rgb(10 + light / 8 + grain, 20 + light / 5 + grain, 28 + light / 5 + grain);
        }
    }
    box(screen, 3, 3, width - 6, 1, 0xff6c543cu);
    box(screen, 3, 156, width - 6, 1, 0xff6c543cu);
    box(screen, 3, 4, 1, 152, 0xff594632u);
    box(screen, width - 4, 4, 1, 152, 0xff594632u);
}

static void public_room_label(const struct canvas *screen, const char *id, const char *title,
                              int players, char *out, size_t size)
{
    if (title && title[0]) {
        snprintf(out, size, wording(screen, "%s    %d of 4", "%s    %d sur 4", "%s    %d von 4", "%s    %d di 4", "%s    %d de 4"), title, players);
        return;
    }
    /* a public room without a name of its own; the trees of French, Italian and Spanish with their article */
    static const char *const places[][SS_LANG_COUNT] = {
        {"Fort", "Fort", "fort", "Forte", "Fuerte"},
        {"Gate", "Porte", "tor", "Porta", "Puerta"},
        {"Hall", "Salle", "halle", "Sala", "Salón"},
        {"Tower", "Tour", "turm", "Torre", "Torre"},
        {"Camp", "Camp", "lager", "Campo", "Campo"},
        {"Keep", "Donjon", "burg", "Rocca", "Castillo"},
        {"Shrine", "Temple", "schrein", "Tempio", "Templo"},
        {"Bridge", "Pont", "brücke", "Ponte", "Puente"}
    };
    static const char *const trees[][SS_LANG_COUNT] = {
        {"Cedar", "du Cèdre", "Zedern", "del Cedro", "del Cedro"},
        {"Pine", "du Pin", "Kiefern", "del Pino", "del Pino"},
        {"Oak", "du Chêne", "Eichen", "del Rovere", "del Roble"},
        {"Elm", "de l'Orme", "Ulmen", "dell'Olmo", "del Olmo"},
        {"Ash", "du Frêne", "Eschen", "del Frassino", "del Fresno"},
        {"Yew", "de l'If", "Eiben", "del Tasso", "del Tejo"},
        {"Alder", "de l'Aulne", "Erlen", "dell'Ontano", "del Aliso"},
        {"Maple", "de l'Érable", "Ahorn", "dell'Acero", "del Arce"},
        {"Birch", "du Bouleau", "Birken", "del Faggio", "del Abedul"},
        {"Willow", "du Saule", "Weiden", "del Salice", "del Sauce"},
        {"Fir", "du Sapin", "Tannen", "dell'Abete", "del Abeto"},
        {"Larch", "du Mélèze", "Lärchen", "del Larice", "del Alerce"},
        {"Poplar", "du Peuplier", "Pappel", "del Pioppo", "del Álamo"},
        {"Cypress", "du Cyprès", "Zypressen", "del Cipresso", "del Ciprés"},
        {"Hazel", "du Noisetier", "Hasel", "del Nocciolo", "del Avellano"},
        {"Walnut", "du Noyer", "Walnuss", "del Noce", "del Nogal"}
    };
    static const char *const colours[][SS_LANG_COUNT] = {
        {"Silver", "Argenté", "Silber", "Argentato", "Plateado"},
        {"Golden", "Doré", "Gold", "Dorato", "Dorado"},
        {"White", "Blanc", "Weiß", "Bianco", "Blanco"},
        {"Copper", "Cuivré", "Kupfer", "Ramato", "Cobrizo"},
        {"Red", "Rouge", "Rot", "Rosso", "Rojo"},
        {"Green", "Vert", "Grün", "Verde", "Verde"},
        {"Blue", "Bleu", "Blau", "Blu", "Azul"},
        {"Grey", "Gris", "Grau", "Grigio", "Gris"},
        {"Black", "Noir", "Schwarz", "Nero", "Negro"},
        {"Amber", "Ambré", "Bernstein", "Ambrato", "Ámbar"},
        {"Violet", "Violet", "Violett", "Viola", "Violeta"},
        {"Ivory", "Ivoire", "Elfenbein", "Avorio", "Marfil"},
        {"Jade", "Jade", "Jade", "Giada", "Jade"},
        {"Bronze", "Bronze", "Bronze", "Bronzeo", "Bronce"},
        {"Pearl", "Nacré", "Perlen", "Perlato", "Perla"},
        {"Ochre", "Ocre", "Ocker", "Ocra", "Ocre"}
    };
    uint32_t label = 0;
    for (int n = 0; n < SS_ROOM_CODE_LENGTH; ++n)
        label = label * 37u + (unsigned char)id[n];
    int lang = screen->language;
    const char *place = places[(label >> 8) & 7][lang];
    const char *tree = trees[(label >> 4) & 15][lang];
    const char *colour = colours[label & 15][lang];
    const char *form = lang == SS_LANG_DE ? "%s-%s%s" : "%s %s %s";
    char name[72];
    if (lang == SS_LANG_EN || lang == SS_LANG_DE)
        snprintf(name, sizeof name, form, colour, tree, place);
    else
        snprintf(name, sizeof name, form, place, tree, colour);
    snprintf(out, size, wording(screen, "%s    %d of 4", "%s    %d sur 4", "%s    %d von 4", "%s    %d di 4", "%s    %d de 4"), name, players);
    if (text_columns(screen, out) > (screen->width > 300 ? 250 : 198))         /* its row in the list */
        snprintf(out, size, "%s  %d/4", name, players);
}

static void draw_room_menu(const struct canvas *screen)
{
    int middle = screen->width / 2;
    int wide = screen->width > 300 ? 272 : 220;
    int left = middle - wide / 2;
    uint32_t copper = 0xff976e46u, gold = 0xfff7d894u, white = 0xffe5eee1u;

    background(screen);
    panel(screen, left, 9, wide, 22, copper, 0xff203940u);
    text(screen, middle, 20, room_menu.page == ROOM_NAME ?
         wording(screen, "Room name", "Nom du salon", "Name des Raums", "Nome della stanza", "Nombre de sala") :
         wording(screen, "LOBBY", "SALONS", "LOBBY", "STANZE", "SALAS"), gold);
    if (room_menu.page == ROOM_NAME) {
        panel(screen, left + 9, 34, wide - 18, 18, copper, 0xff182f36u);
        text(screen, middle, 42, room_menu.title_length ? room_menu.title : "ShiningSource-01",
             room_menu.title_length ? white : gold);
        for (int i = 0; i < (int)sizeof room_keys - 1; ++i) {
            int x = middle - 92 + i % 8 * 23, y = 55 + i / 8 * 14;
            int current = room_menu.key == i;
            panel(screen, x, y, 22, 13, current ? gold : copper, current ? 0xff35534eu : 0xff213a40u);
            char letter[2] = { room_keys[i], '\0' };
            text(screen, x + 11, y + 6, room_keys[i] == ' ' ? wording(screen, "Sp", "Esp", "Leer", "Spz", "Esp") : letter,
                 current ? gold : white);
        }
        text(screen, middle, 132, wording(screen, "A Letter    L Erase", "A Lettre    L Effacer", "A Buchstabe    L Löschen", "A Lettera    L Cancella", "A Letra    L Borrar"), white);
        text(screen, middle, 146, wording(screen, "Start Create    B Back", "Start Créer    B Retour", "Start Erstellen    B Zurück", "Start Crea    B Indietro", "Start Crear    B Atrás"), white);
        return;
    }
    if (room_menu.page == ROOM_LIST) {
        uint32_t selected = 0xff35534eu, normal = 0xff213a40u;
        if (room_menu.count >= 0) {
            panel(screen, left + 9, 33, wide - 18, 20,
                  room_menu.position == 0 ? gold : copper, room_menu.position == 0 ? selected : normal);
            text(screen, middle, 43, wording(screen, "Create room", "Créer un salon", "Raum erstellen", "Crea stanza", "Crear sala"), room_menu.position == 0 ? gold : white);
        }
        for (int i = 0; i < room_menu.count; ++i) {
            const struct ss_lobby_room *entry = &room_menu.rooms[i];
            char line[80];
            public_room_label(screen, entry->id, entry->title, entry->players, line, sizeof line);
            int current = room_menu.position == i + 1;
            int y = 54 + i * 20;
            panel(screen, left + 9, y, wide - 18, 19, current ? gold : copper, current ? selected : normal);
            text(screen, middle, y + 9, line, current ? gold : white);
        }
        if (room_menu.count <= 0) {
            const char *status = room_menu.count == 0 ? wording(screen, "No open rooms", "Aucun salon ouvert", "Keine offenen Räume", "Nessuna stanza aperta", "No hay salas abiertas") :
                room_menu.count == -1 ? wording(screen, "Looking for rooms", "Recherche de salons", "Räume werden gesucht", "Ricerca di stanze", "Buscando salas") :
                room_menu.count == -3 ? wording(screen, "This version is too old", "Cette version est trop ancienne", "Diese Version ist zu alt", "Questa versione è troppo vecchia", "Esta versión es muy antigua") :
                room_menu.count == -4 ? wording(screen, "The server needs an update", "Le serveur doit être mis à jour", "Der Server braucht ein Update", "Il server va aggiornato", "El servidor necesita actualizarse") :
                    wording(screen, "Lobby server unavailable", "Serveur indisponible", "Server nicht erreichbar", "Server non disponibile", "Servidor no disponible");
            text(screen, middle, 83, status, white);
        }
        text(screen, middle, 144, room_menu.count < 0 && !room_menu.pages ?
            wording(screen, "B Back", "B Retour", "B Zurück", "B Indietro", "B Atrás") : room_menu.next || room_menu.pages ?
            wording(screen, "A Select   Left Right Page   B Back", "A Choisir   Gauche Droite Page   B Retour", "A Wählen   Links Rechts Seite   B Zurück", "A Scegli   Sin Des Pagina   B Indietro", "A Elegir   Izq Der Página   B Atrás") :
            wording(screen, "A Select    B Back", "A Choisir    B Retour", "A Wählen    B Zurück", "A Scegli    B Indietro", "A Elegir    B Atrás"), white);
        return;
    }

    panel(screen, left, 47, wide, 68, copper, 0xff203c44u);
    const char *status = room_menu.page == ROOM_CONNECTING ? wording(screen, "Connecting to relay", "Connexion au serveur", "Verbindung zum Server", "Connessione al server", "Conectando al servidor") :
        room_menu.page == ROOM_IN_GAME ? wording(screen, "Room already playing", "Partie déjà en cours", "Raum spielt bereits", "Partita già in corso", "Sala ya en juego") :
        room_menu.page == ROOM_UPDATE ? wording(screen, "This version is too old", "Cette version est trop ancienne", "Diese Version ist zu alt", "Questa versione è troppo vecchia", "Esta versión es muy antigua") :
        wording(screen, "Room unavailable", "Salon indisponible", "Raum nicht verfügbar", "Stanza non disponibile", "Sala no disponible");
    text(screen, middle, 81, status, room_menu.page == ROOM_CONNECTING ? white : 0xfff0ac86u);
    text(screen, middle, 139, wording(screen, "B Back", "B Retour", "B Zurück", "B Indietro", "B Atrás"), white);
}

/* Animation 8 is the front-facing pose used by the original save-slot screen. Like sub_08007CF0,
 * each frame resolves a list of native object offsets, shapes, flips and 4bpp tile indices. */
static int character(const struct canvas *screen, int center, int feet, int class_id, int palette_id)
{
    static const uint8_t widths[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
    static const uint8_t heights[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    if (class_id < 0 || class_id >= CLASSES)
        return 0;
    const uint8_t *class_record = rom_span(CLASS_TABLE + class_id * CLASS_SIZE, 4);
    unsigned id = read32(class_record) & 0xffffu;
    const uint8_t *meta = resource(5, id, 12);
    const uint8_t *tiles = resource(6, 2 * id, 32);
    const uint8_t *palettes = resource(6, 2 * id + 1, 32);
    const uint8_t *next_tiles = resource(6, 2 * id + 2, 32);
    if (!meta || !tiles || !palettes || !next_tiles || next_tiles <= palettes || read16(meta + 2) <= 8)
        return 0;
    unsigned palette_count = (unsigned)(next_tiles - palettes) / 32;
    if (palette_id < 0 || (unsigned)palette_id >= palette_count)
        palette_id = 0;
    const uint8_t *anim = from_offset(meta, read32(meta + 8), 9 * 12);
    if (!anim)
        return 0;
    anim += 8 * 12;
    const uint8_t *list = from_offset(anim, read32(anim + 8), 2);
    const uint8_t *frames = from_offset(meta, read32(meta + 4), 12);
    const uint8_t *frame = list && frames ? from_offset(frames, read16(list) * 12, 12) : NULL;
    if (!frame || read16(frame + 2) > 32)
        return 0;
    unsigned count = read16(frame + 2);
    const uint8_t *object = from_offset(frame, read32(frame + 8), count * 8);
    if (!object)
        return 0;
    const uint8_t *palette = palettes + palette_id * 32;
    int drew_pixel = 0;
    for (unsigned i = count; i > 0; i--) {
        const uint8_t *part = object + (i - 1) * 8;
        unsigned attr0 = read16(part), attr1 = read16(part + 2);
        unsigned shape = attr0 >> 14, size = attr1 >> 14;
        if (shape > 2 || (attr0 & 0x2100u))
            continue;
        int w = widths[shape][size], h = heights[shape][size];
        unsigned tile = read16(part + 4) & 0xfff;
        const uint8_t *pixels = from_offset(tiles, tile * 32, (unsigned)w * h / 2);
        if (!pixels || pixels + (unsigned)w * h / 2 > palettes)
            continue;
        int ox = (int)(attr1 & 255) - (int)(attr1 & 256);
        int oy = (int)(attr0 & 127) - (int)(attr0 & 128);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                /* Clip only to the portrait cell, so a damaged descriptor cannot cover the name or UI. */
                if (ox + x < -22 || ox + x >= 22 || oy + y < -34 || oy + y >= 3)
                    continue;
                int px = attr1 & 0x1000u ? w - 1 - x : x;
                int py = attr1 & 0x2000u ? h - 1 - y : y;
                unsigned color = nibble(pixels + ((py / 8) * (w / 8) + px / 8) * 32 + (py & 7) * 4, px & 7);
                if (color) {
                    unsigned gba = read16(palette + 2 * color);
                    screen->pixels[(feet + oy + y) * screen->width + center + ox + x] =
                        rgb((gba & 31) * 255 / 31, ((gba >> 5) & 31) * 255 / 31, ((gba >> 10) & 31) * 255 / 31);
                    drew_pixel = 1;
                }
            }
    }
    return drew_pixel;
}

int ss_link_screen_draw(uint32_t *pixels, int width)
{
    static const char *const phase[][SS_LANG_COUNT] = {
        {"Open", "Libre", "Frei", "Libero", "Libre"}, {"Linked", "Relié", "Online", "Collegato", "En línea"},
        {"Save slot", "Fichier", "Datei", "File", "Ranura"}, {"Creating", "Création", "Erstellt", "Crea", "Creando"},
        {"Ready", "Prêt", "Bereit", "Pronto", "Listo"}, {"In game", "En jeu", "Im Spiel", "In gioco", "Jugando"},
        {"Rejoining", "Revient", "Zurück", "Rientra", "Vuelve"}};
    static const uint32_t phase_color[] = {0xff778f8du, 0xff85c3c6u, 0xfff1cc86u, 0xfff1cc86u,
                                           0xffb7e4a5u, 0xffb7e4a5u, 0xffdd986cu};
    if (room_menu.page == ROOM_CLOSED && !ss_net_roster_lobby())
        return 0;
    const uint8_t *rom = rom_span(0, ROM_SIZE);
    if (memcmp(rom + 0xac, "AU2P", 4) || memcmp(rom + ARCHIVE, "SSDT", 4))
        return 0;
    const uint8_t *font = resource(4, 0, FONT_CELL * FONT_GLYPHS);
    if (!font)
        return 0;
    struct canvas screen = { pixels, font, width, ss_game_language_current() };
    if (room_menu.page != ROOM_CLOSED) {
        draw_room_menu(&screen);
        return 1;
    }

    /* Native WIN0 hides every layer when entering or leaving the lobby. Match the cartridge's blackout. */
    int lit = 0;
    int native_left = (width - SS_SCREEN_W) / 2;
    for (int y = 4; y < SS_SCREEN_H && !lit; y += 8)
        for (int x = 4; x < SS_SCREEN_W; x += 8)
            lit |= (pixels[y * width + native_left + x] & 0xffffffu) != 0;
    if (!lit) {
        box(&screen, 0, 0, width, SS_SCREEN_H, 0xff000000u);
        return 1;
    }

    struct ss_net_roster_entry seats[4];
    int occupied = ss_net_roster(seats);
    int gap = width > 300 ? 8 : 4;
    int card = ((width > 408 ? 400 : width - 16) - 3 * gap) / 4;
    int content = 4 * card + 3 * gap;
    int left = (width - content) / 2;
    uint32_t copper = 0xff976e46u, gold = 0xfff7d894u, white = 0xffe5eee1u;

    background(&screen);

    char room[80];
    const char *public_id = ss_net_lobby_room_id();
    if (public_id)
        public_room_label(&screen, public_id, ss_net_lobby_room_title(), occupied, room, sizeof room);
    else
        snprintf(room, sizeof room, wording(&screen, "%d of 4 linked", "%d sur 4 connectés", "%d von 4 verbunden", "%d di 4 collegati", "%d de 4 en línea"), occupied);
    text(&screen, width / 2, 19, wording(&screen, "LOBBY", "SALONS", "LOBBY", "STANZE", "SALAS"), gold);
    text(&screen, width / 2, 35, room, white);

    for (int i = 0; i < 4; i++) {
        const struct ss_net_roster_entry *seat = &seats[i];
        unsigned stage = (unsigned)seat->stage;
        if (stage >= sizeof phase / sizeof *phase)
            stage = SS_ROSTER_EMPTY;
        int x = left + i * (card + gap), center = x + card / 2;
        uint32_t edge = seat->local ? 0xffd7a760u : stage == SS_ROSTER_EMPTY ? 0xff4b6264u : copper;
        panel(&screen, x, 49, card, 76, edge, stage == SS_ROSTER_EMPTY ? 0xff162b31u : 0xff29474du);
        box(&screen, x + 3, 93, card - 6, 1, edge);
        box(&screen, center - 12, 88, 24, 2, 0xff1a343au);
        if (stage == SS_ROSTER_EMPTY || !character(&screen, center, 88, seat->class_id, seat->palette_id)) {
            uint32_t pip = stage == SS_ROSTER_EMPTY ? 0xff476368u : phase_color[stage];
            box(&screen, center - 4, 69, 8, 6, pip);
            box(&screen, center - 2, 67, 4, 2, pip);
            box(&screen, center - 2, 75, 4, 2, pip);
        }
        char player[16];
        snprintf(player, sizeof player, wording(&screen, "Player %d", card < 65 ? "J %d" : "Joueur %d", card < 65 ? "Sp %d" : "Spieler %d",
                                                        card < 65 ? "G %d" : "Giocatore %d", card < 65 ? "J %d" : "Jugador %d"), i + 1);
        const char *name = seat->local ? wording(&screen, "You", "Toi", "Du", "Tu", "Tú") :
                           i == 0 ? wording(&screen, "Host", "Hôte", "Host", "Host", "Creador") : player;
        text(&screen, center, 102, name, seat->local ? gold : white);
        text(&screen, center, 116, phase[stage][screen.language], phase_color[stage]);
    }

    const char *action = wording(&screen, "Waiting for host    B Back", "Attente de l'hôte    B Retour", "Warten auf den Host    B Zurück", "In attesa dell'host    B Indietro", "Esperando al anfitrión    B Atrás");
    if (seats[0].local)
        action = ss_net_roster_can_start() ? wording(&screen, "A Start    B Back", "A Jouer    B Retour", "A Start    B Zurück", "A Gioca    B Indietro", "A Jugar    B Atrás") :
                 wording(&screen, "Waiting for players    B Back", "Attente de joueurs    B Retour", "Warten auf Spieler    B Zurück", "In attesa di giocatori    B Indietro", "Esperando jugadores    B Atrás");
    panel(&screen, left, 132, content, 16, copper, 0xff182f36u);
    text(&screen, width / 2, 140, action, white);
    return 1;
}
