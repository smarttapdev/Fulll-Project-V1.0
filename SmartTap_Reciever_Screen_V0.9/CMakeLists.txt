SET(SOURCES ui_HomeScreen.c
    ui_DetailsScreen.c
    ui_SettingsSelectionScreen.c
    ui_TapSettingsScreen.c
    ui_LoadingScreen.c
    ui_SyncScreen.c
    ui_NoKegScreen.c
    ui_theme_manager.c
    ui_themes.c
    ui.c
    ui_comp_hook.c
    ui_helpers.c)

add_library(ui ${SOURCES})
