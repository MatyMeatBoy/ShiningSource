/* The "Quality of life" page of the launcher: additions of the port the original game does not have, each
 * one a setting that is off until the player ticks it. Part of launcher.cpp (included once, after the settings
 * and text() exist); kept in its own file so the page can grow without touching the rest.
 *
 * Experimental: "L and R bars: LT / RT step backwards" (setting qol_bars, SS_QOL_BARS=1 for the game) and the
 * two keyboard keys of the same actions (setting keys_qol, SS_KEYS_QOL: two SDL scancodes). See
 * runtime/core/qol.c for what the game does with them. */

static const int QOL_DEFAULT_KEYS[2] = { SDL_SCANCODE_D, SDL_SCANCODE_F };
static int qol_capture = -1;        /* the key box waiting for a press, or -1 */

static void qol_keys(int *out)
{
    std::string list = setting("keys_qol");
    const char *at = list.c_str();
    for (int i = 0; i < 2; i++) {
        char *end;
        long value = strtol(at, &end, 10);
        out[i] = end != at && value >= 1 && value < SDL_SCANCODE_COUNT ? (int)value : QOL_DEFAULT_KEYS[i];
        at = *end == ',' ? end + 1 : end;
    }
}

/* What play() hands to the game. */
static void qol_environment()
{
    SetEnvironmentVariableA("SS_QOL_BARS", setting("qol_bars", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_TOWN_SPAWN", setting("qol_town_spawn", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_STASH", setting("qol_stash", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_EVADE_FIX", setting("qol_evade_fix", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_COUNTER_FIX", setting("qol_counter_fix", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_NEXT_EXP", setting("qol_next_exp", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_QUICK_SWAP", setting("qol_quick_swap", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_FORGE", setting("qol_forge", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_FAST_DIALOGS", setting("qol_fast_dialogs", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_CARDS", setting("qol_cards", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_QOL_LEVEL_CAP", setting("qol_level_cap", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_SHADER", setting("shader").empty() ? nullptr : setting("shader").c_str());
    SetEnvironmentVariableA("SS_GBA_COLOR", setting("gba_color", "0") == "1" ? "1" : nullptr);
    SetEnvironmentVariableA("SS_KEYS_QOL", setting("keys_qol").empty() ? nullptr : setting("keys_qol").c_str());
}

static void qol_page(const ImVec4 &gold, const ImVec4 &dim)
{
    bool bars = setting("qol_bars", "0") == "1";
    int keys[2];
    qol_keys(keys);

    ImGui::TextColored(gold, "%s", text("Quality of life", "Calidad de vida"));
    ImGui::TextWrapped("%s", text("Additions of the port that the original game does not have. Everything here is off until you tick it; with all of it off the game plays exactly as on the cartridge.",
                                  "A\xC3\xB1" "adidos del port que el juego original no tiene. Todo est\xC3\xA1 desactivado hasta que lo marques; con todo desactivado el juego se juega exactamente como en el cartucho."));
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextColored(gold, "%s", text("Experimental", "Experimental"));
    ImGui::TextColored(dim, "%s", text("New and little tested. Tell us how they feel.", "Nuevas y poco probadas. Cu\xC3\xA9ntanos qu\xC3\xA9 tal van."));
    ImGui::Spacing();
    if (ImGui::Checkbox(text("L and R bars: LT / RT step backwards", "Barras L y R: LT / RT retroceden"), &bars)) {
        settings["qol_bars"] = bars ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("In the game L and R only move the quick bars (weapons at the left, items at the right) to the next slot. With this on, the controller's left trigger (LT, L2) moves the L bar one slot back and the right trigger (RT, R2) the R bar; L and R still move them forwards. Online it is enough that you have it on: the other players see the same result.",
                                  "En el juego L y R solo mueven las barras r\xC3\xA1pidas (armas a la izquierda, objetos a la derecha) a la casilla siguiente. Con esto activado, el gatillo izquierdo del mando (LT, L2) mueve la barra L una casilla hacia atr\xC3\xA1s y el gatillo derecho (RT, R2) la barra R; L y R siguen movi\xC3\xA9ndolas hacia delante. En l\xC3\xADnea basta con que lo tengas t\xC3\xBA: los dem\xC3\xA1s jugadores ven el mismo resultado."));
    ImGui::Spacing();
    ImGui::BeginDisabled(!bars);
    if (ImGui::BeginTable("qol keys", 2, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn(text("Action", "Acci\xC3\xB3n"), 0, 230);
        ImGui::TableSetupColumn(text("Keyboard", "Teclado"), 0, 190);
        ImGui::TableHeadersRow();
        for (int i = 0; i < 2; i++) {
            const char *name = SDL_GetScancodeName((SDL_Scancode)keys[i]);
            std::string label = qol_capture == i ? text("press a key...", "pulsa una tecla...") : (name && *name ? name : "?");
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(i ? text("R bar backwards (RT)", "Barra R hacia atr\xC3\xA1s (RT)") : text("L bar backwards (LT)", "Barra L hacia atr\xC3\xA1s (LT)"));
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            if (ImGui::Button((label + "##qol").c_str(), ImVec2(180, 0)))
                qol_capture = i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndDisabled();
    ImGui::Spacing();
    bool stash_tabs = setting("qol_stash_tabs", "0") == "1";
    if (ImGui::Checkbox(text("Global stash tabs", "Pesta\xC3\xB1" "as de almac\xC3\xA9n globales"), &stash_tabs)) {
        settings["qol_stash_tabs"] = stash_tabs ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Shares the highest unlocked storage tab count (1-5) across all character slots.",
                                  "Comparte la mayor cantidad de pesta\xC3\xB1" "as desbloqueadas del almac\xC3\xA9n (1-5) entre todos los personajes."));
    if (qol_capture >= 0) {             /* the box waits: the first key held is the new one, Esc cancels */
        int count = 0;
        const bool *state = SDL_GetKeyboardState(&count);
        for (int code = 1; code < count && qol_capture >= 0; code++)
            if (state[code]) {
                if (code != SDL_SCANCODE_ESCAPE) {
                    keys[qol_capture] = code;
                    settings["keys_qol"] = std::to_string(keys[0]) + "," + std::to_string(keys[1]);
                    save_settings();
                }
                qol_capture = -1;
            }
    }
    if (ImGui::Button(text("Restore default keys (D, F)", "Restaurar teclas (D, F)"))) {
        settings.erase("keys_qol");
        save_settings();
        qol_capture = -1;
    }
    ImGui::Spacing();
    bool town_spawn = setting("qol_town_spawn", "0") == "1";
    if (ImGui::Checkbox(text("Town square spawn", "Aparecer en la plaza"), &town_spawn)) {
        settings["qol_town_spawn"] = town_spawn ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Spawns in the town square (in front of the castle, same spot as Angel Ring) when loading a save or returning from a dungeon instead of the inn bed.",
                                  "Aparece en la plaza de la ciudad (frente al castillo, el mismo punto que Angel Ring) al cargar partida o volver de una mazmorra en lugar de la cama."));
    bool stash = setting("qol_stash", "0") == "1";
    if (ImGui::Checkbox(text("Shared storage between characters", "Almac\xC3\xA9n compartido entre personajes"), &stash)) {
        settings["qol_stash"] = stash ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Shares the 75-slot town storage across all 8 character slots using a separate stash file.",
                                  "Comparte el almac\xC3\xA9n de 75 casillas de la ciudad entre los 8 espacios de personaje usando un archivo separado."));
    bool evade_fix = setting("qol_evade_fix", "0") == "1";
    if (ImGui::Checkbox(text("Fix: Brawler Evade skill (4% per level)", "Correcci\xC3\xB3n: habilidad Evasi\xC3\xB3" "n (4% por nivel)"), &evade_fix)) {
        settings["qol_evade_fix"] = evade_fix ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("In the original GBA game, Brawler skill 2 (Evade) is never read. When enabled, grants 4% dodge chance per level on incoming enemy hits.",
                                  "En el juego original de GBA, la habilidad 2 (Evade) nunca se lee. Al activarlo, otorga un 4% de esquiva por nivel ante ataques enemigos."));
    bool counter_fix = setting("qol_counter_fix", "0") == "1";
    if (ImGui::Checkbox(text("Fix: Warrior Counter skill (8% per level)", "Correcci\xC3\xB3n: Contraataque guerrero (8% por nivel)"), &counter_fix)) {
        settings["qol_counter_fix"] = counter_fix ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("In the original GBA game, Warrior skill 4 (Counter) never populates the counter stat on shield block. When enabled, applies 8% per level.",
                                  "En el juego original de GBA, la habilidad 4 (Counter) nunca rellena el valor de contraataque al bloquear. Al activarlo, aplica un 8% por nivel."));
    bool next_exp = setting("qol_next_exp", "0") == "1";
    if (ImGui::Checkbox(text("Experience missing for the next level", "Experiencia que falta para el siguiente nivel"), &next_exp)) {
        settings["qol_next_exp"] = next_exp ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Shows it under your experience on the status screen.", "La muestra debajo de tu experiencia en la pantalla de estado."));
    bool quick_swap = setting("qol_quick_swap", "0") == "1";
    if (ImGui::Checkbox(text("L / R: instant swap", "L / R: cambio r\xC3\xA1pido"), &quick_swap)) {
        settings["qol_quick_swap"] = quick_swap ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Switches the weapon or quick-item slot immediately on the first press of L or R, even when the quick bar is closed.",
                                  "Cambia de arma u objeto r\xC3\xA1pido en la primera pulsaci\xC3\xB3n de L o R, incluso con la barra cerrada."));
    bool forge = setting("qol_forge", "0") == "1";
    if (ImGui::Checkbox(text("Forge assistant", "Asistente de forja"), &forge)) {
        settings["qol_forge"] = forge ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Shows live recipe classification, material value/tier thresholds, and blacksmith favor rate on the forging screen.",
                                  "Muestra la receta, valor/nivel de materiales y favor del herrero en la pantalla de forja."));
    bool fast_dialogs = setting("qol_fast_dialogs", "0") == "1";
    if (ImGui::Checkbox(text("Fast dialogs", "Di\xC3\xA1logos r\xC3\xA1pidos"), &fast_dialogs)) {
        settings["qol_fast_dialogs"] = fast_dialogs ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Renders dialog text instantly and lets you hold B or Start to advance and close normal dialogs (pausing on Yes/No choices).",
                                  "Muestra el texto al instante y permite mantener B o Start para avanzar y cerrar di\xC3\xA1logos normales (se detiene en elecciones S\xC3\xAD/No)."));
    bool cards = setting("qol_cards", "0") == "1";
    if (ImGui::Checkbox(text("Global monster cards", "Cartas de monstruos globales"), &cards)) {
        settings["qol_cards"] = cards ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Shares collected monster cards across all character slots using a separate .cards file.",
                                  "Comparte las cartas de monstruos entre todos los personajes usando un archivo .cards separado."));
    bool level_cap = setting("qol_level_cap", "0") == "1";
    if (ImGui::Checkbox(text("Level cap 300", "Nivel m\xC3\xA1x 300"), &level_cap)) {
        settings["qol_level_cap"] = level_cap ? "1" : "0";
        save_settings();
    }
    ImGui::TextWrapped("%s", text("Raises the character level cap from 200 to 300 with an extended XP curve and safe SP cap.",
                                  "Sube el nivel m\xC3\xA1ximo de 200 a 300 con curva de EXP extendida y tope seguro de SP."));
    static const char *const shaders[] = { "Off", "Sharp Bilinear", "LCD Grid", "LCD RGB", "Scanlines", "CRT", "Scale2x" };
    int shader = atoi(setting("shader", "0").c_str());
    if (shader < 0 || shader > 6) shader = 0;
    if (ImGui::Combo("Shader", &shader, shaders, 7)) {
        settings["shader"] = std::to_string(shader);
        save_settings();
    }
    bool gba_color = setting("gba_color", "0") == "1";
    if (ImGui::Checkbox(text("GBA color correction", "Correcci\xC3\xB3n de color GBA"), &gba_color)) {
        settings["gba_color"] = gba_color ? "1" : "0";
        save_settings();
    }
}
