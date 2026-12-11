#pragma once

#include <QColor>
#include <QPalette>

namespace lightplay::ui {

// Custom-painted skin foundation. QSS is deliberately not used for the
// main chrome: it re-polishes on every state change and was measured as
// the slow path in research area 02. Widgets paint from these tokens.
struct ThemeTokens {
    QColor windowBackground{0x14, 0x16, 0x1A};
    QColor surface{0x1D, 0x20, 0x26};
    QColor surfaceRaised{0x26, 0x2A, 0x33};
    QColor textPrimary{0xF2, 0xF4, 0xF7};
    QColor textSecondary{0xA7, 0xAE, 0xBC};
    QColor accent{0x2E, 0xC4, 0xB6};
    QColor loudPeak{0xFF, 0x8A, 0x3D};   // waveform scream/gunshot peaks
    QColor dangerPeak{0xFF, 0x4D, 0x4D};
    QColor waveform{0x5B, 0x8D, 0xEF};
    int cornerRadius = 8;
    int controlHeight = 36;
};

[[nodiscard]] const ThemeTokens& theme() noexcept;
// Skin variants (QQ Player had skins): dark (default) / light. Applied
// live via palette; waveform repaints from theme() tokens.
void setLightTheme(bool light) noexcept;
[[nodiscard]] bool lightTheme() noexcept;
[[nodiscard]] QPalette makePalette(const ThemeTokens& tokens);

} // namespace lightplay::ui
