#pragma once

#include <QString>
#include <QTranslator>

namespace lightplay::ui {

// Embedded Arabic translation for every user-visible tr() string.
//
// Why embedded instead of the usual .ts/.qm + qt_add_translations?
// qt_add_translations needs Qt6 LinguistTools (lrelease), which lives
// in the qttools archive; the CI Qt install (install-qt-action with no
// extra modules/archives specified) does not guarantee it, and a .qm
// would also need deployment next to the executable. A QTranslator
// subclass over a static table needs qtbase only, cannot go missing,
// and costs nothing measurable (lookups happen while building the UI).
// If more languages are added later, migrating this table to .ts/.qm
// is mechanical: contexts and source strings are already exact.
class ArabicTranslator final : public QTranslator {
public:
    explicit ArabicTranslator(QObject* parent = nullptr)
        : QTranslator(parent) {}

    [[nodiscard]] bool isEmpty() const override { return false; }
    [[nodiscard]] QString translate(const char* context,
                                    const char* sourceText,
                                    const char* disambiguation = nullptr,
                                    int n = -1) const override;
};

// Language choice (QSettings "ui/language": "auto" | "en" | "ar").
// Auto follows the system locale. Applied at startup in main(), so a
// change from the Language menu takes effect on next launch with the
// whole interface (translator + layout direction) consistent.
[[nodiscard]] bool arabicUiSelected();
[[nodiscard]] bool rtlLayoutSelected();

}  // namespace lightplay::ui
