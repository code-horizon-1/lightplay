#include "ui/theme.hpp"

namespace lightplay::ui {

const ThemeTokens& theme() noexcept {
    static const ThemeTokens tokens;
    return tokens;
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
