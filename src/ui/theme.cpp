#include "ui/theme.hpp"

namespace lightplay::ui {

namespace {
bool g_light = false;
ThemeTokens darkTokens() { return ThemeTokens{}; }
ThemeTokens lightTokens() {
    ThemeTokens t;
    t.windowBackground = QColor(0xF4, 0xF6, 0xF8);
    t.surface = QColor(0xFF, 0xFF, 0xFF);
    t.surfaceRaised = QColor(0xE6, 0xEA, 0xEF);
    t.textPrimary = QColor(0x17, 0x1B, 0x21);
    t.textSecondary = QColor(0x5A, 0x64, 0x72);
    t.accent = QColor(0x0B, 0x8F, 0x83);
    return t;
}
}  // namespace
void setLightTheme(bool light) noexcept { g_light = light; }
bool lightTheme() noexcept { return g_light; }
const ThemeTokens& theme() noexcept {
    static const ThemeTokens dark = darkTokens();
    static const ThemeTokens light = lightTokens();
    return g_light ? light : dark;
}

QPalette makePalette(const ThemeTokens& tokens) {
    QPalette palette;
    palette.setColor(QPalette::Window, tokens.windowBackground);
    palette.setColor(QPalette::WindowText, tokens.textPrimary);
    palette.setColor(QPalette::Base, tokens.surface);
    palette.setColor(QPalette::AlternateBase, tokens.surfaceRaised);
    palette.setColor(QPalette::Text, tokens.textPrimary);
    palette.setColor(QPalette::Button, tokens.surfaceRaised);
    palette.setColor(QPalette::ButtonText, tokens.textPrimary);
    palette.setColor(QPalette::Highlight, tokens.accent);
    palette.setColor(QPalette::HighlightedText, tokens.windowBackground);
    palette.setColor(QPalette::PlaceholderText, tokens.textSecondary);
    return palette;
}

} // namespace lightplay::ui
