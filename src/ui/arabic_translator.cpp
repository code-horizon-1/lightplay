#include "ui/arabic_translator.hpp"

#include <QLocale>
#include <QSettings>

#include <cstring>

namespace lightplay::ui {
namespace {

struct Entry {
    const char* context;
    const char* source;
    const char* arabic;
};

// Every user-visible tr() string in the application, translated.
// Coverage is verified by extracting tr() literals from the sources and
// diffing against this table (see docs/FEATURE_PARITY.md); keep the two
// in sync when adding strings. Embedded instead of a .qm file so the
// build needs no LinguistTools/lrelease (not guaranteed by the CI Qt
// install) and no translation file can go missing at deployment.
const Entry kEntries[] = {
    {"lightplay::ui::MainWindow", "Resumed from sleep - press Play to continue", "استؤنف من النوم - اضغط تشغيل للمتابعة"},
    {"lightplay::ui::MainWindow", "update feed must be HTTPS", "يجب أن تكون خلاصة التحديث عبر HTTPS"},
    {"lightplay::ui::MainWindow", "Sharpen / upscale shader (GPU, optional)", "مظلّل الحدة / الرفع (بطاقة الرسوم، اختياري)"},
    {"lightplay::ui::MainWindow", "Shader on (uses GPU while active)", "المظلّل يعمل (يستخدم بطاقة الرسوم أثناء تفعيله)"},
    {"lightplay::ui::MainWindow", "Save local crash dump (opt-in, never uploaded)", "حفظ ملف انهيار محلي (اختياري، لا يُرفع أبدًا)"},
    {"lightplay::ui::MainWindow", "Crash dump setting applies after restarting LightPlay.", "يسري إعداد ملف الانهيار بعد إعادة تشغيل LightPlay."},
    {"lightplay::ui::MainWindow", "Show splash screen at startup", "إظهار شاشة البداية عند التشغيل"},
    {"lightplay::ui::MainWindow", "&Help", "&مساعدة"},
    {"lightplay::ui::MainWindow", "Add folder to media library", "إضافة مجلد إلى مكتبة الوسائط"},
    {"lightplay::ui::MainWindow", "Add folder...", "إضافة مجلد..."},
    {"lightplay::ui::MainWindow", "Arabic subtitle translation cancelled", "أُلغيت ترجمة الكلام إلى عربي"},
    {"lightplay::ui::MainWindow", "Arabic subtitle translation is already running", "ترجمة الكلام إلى عربي تعمل بالفعل"},
    {"lightplay::ui::MainWindow", "Arabic subtitles saved and loaded: %1", "حُفظت الترجمة العربية وحُمّلت: %1"},
    {"lightplay::ui::MainWindow", "Check for updates...", "التحقق من التحديثات..."},
    {"lightplay::ui::MainWindow", "Checking for updates...", "جارٍ التحقق من التحديثات..."},
    {"lightplay::ui::MainWindow", "Could not read the style example file.", "تعذّرت قراءة ملف أمثلة الأسلوب."},
    {"lightplay::ui::MainWindow", "Gemini API key", "مفتاح واجهة Gemini"},
    {"lightplay::ui::MainWindow", "Gemini translation failed: %1", "فشلت ترجمة Gemini: %1"},
    {"lightplay::ui::MainWindow", "Learn subtitle style", "تعلّم أسلوب الترجمة"},
    {"lightplay::ui::MainWindow", "Learn subtitle style from OCR/SRT file...", "تعلّم أسلوب الترجمة من ملف OCR/SRT..."},
    {"lightplay::ui::MainWindow", "LightPlay %1 is available. %2\nOpen the download page?", "LightPlay %1 متاح. %2\nفتح صفحة التحميل؟"},
    {"lightplay::ui::MainWindow", "LightPlay %1 is up to date.", "LightPlay %1 محدّث."},
    {"lightplay::ui::MainWindow", "Media library", "مكتبة الوسائط"},
    {"lightplay::ui::MainWindow", "Media library...", "مكتبة الوسائط..."},
    {"lightplay::ui::MainWindow", "No subtitle lines found in that file.", "لم تُوجد أسطر ترجمة في ذلك الملف."},
    {"lightplay::ui::MainWindow", "No update feed is published yet, or the check failed: %1", "لا توجد خلاصة تحديث منشورة بعد، أو فشل التحقق: %1"},
    {"lightplay::ui::MainWindow", "Open a local video file first, then translate its speech to Arabic subtitles.", "افتح ملف فيديو محليًا أولًا، ثم ترجم كلامه إلى ترجمة عربية."},
    {"lightplay::ui::MainWindow", "Paste your Google AI Studio Gemini API key. It is stored only in LightPlay settings and sent only to Google.", "الصق مفتاح واجهة Gemini من Google AI Studio. يُحفظ فقط في إعدادات LightPlay ويُرسل إلى Google فقط."},
    {"lightplay::ui::MainWindow", "Search media...", "بحث في الوسائط..."},
    {"lightplay::ui::MainWindow", "Send this file's audio (16 kHz mono, about %1 MB upload) to Google Gemini and create Arabic text subtitles? This uses your Gemini quota.", "إرسال صوت هذا الملف (16 كيلوهرتز أحادي، نحو %1 ميغابايت رفع) إلى Google Gemini وإنشاء ترجمة عربية نصية؟ سيستهلك ذلك من حصتك في Gemini."},
    {"lightplay::ui::MainWindow", "Subtitle style examples (*.srt *.txt);;All files (*)", "أمثلة أسلوب الترجمة (*.srt *.txt);;كل الملفات (*)"},
    {"lightplay::ui::MainWindow", "Subtitle style learned from %1 example lines", "تُعلّم أسلوب الترجمة من %1 سطر مثال"},
    {"lightplay::ui::MainWindow", "This update carries an EdDSA signature; signed auto-install arrives with the WinSparkle integration.", "يحمل هذا التحديث توقيع EdDSA؛ التثبيت التلقائي الموقّع يأتي مع تكامل WinSparkle."},
    {"lightplay::ui::MainWindow", "This update has no EdDSA signature in the feed, so LightPlay will not install it automatically.", "لا يحمل هذا التحديث توقيع EdDSA في الخلاصة، لذا لن يثبّته LightPlay تلقائيًا."},
    {"lightplay::ui::MainWindow", "Translate speech to Arabic subtitles", "ترجمة الكلام إلى ترجمة عربية"},
    {"lightplay::ui::MainWindow", "Translate speech to Arabic subtitles (Gemini)...", "ترجمة الكلام إلى ترجمة عربية (Gemini)..."},
    {"lightplay::ui::MainWindow", "Translating speech to Arabic subtitles... %1%", "جارٍ ترجمة الكلام إلى ترجمة عربية... %1٪"},
    {"lightplay::ui::MainWindow", "Translation needs a file with known duration.", "تحتاج الترجمة ملفًا معلوم المدة."},
    {"lightplay::ui::MainWindow", "Update available", "تحديث متاح"},
    {"lightplay::ui::AudioSettingsPanel", "Realtime mode: analyse 2 seconds ahead while playing", "الوضع الفوري: تحليل ثانيتين للأمام أثناء التشغيل"},
    {"lightplay::ui::AudioSettingsPanel", "Exciter (fidelity)", "المُحفّز (النقاء)"},
    {"lightplay::ui::AudioSettingsPanel", "Reverb (ambience)", "الصدى (الأجواء)"},
    {"lightplay::ui::MainWindow", "Search subtitles online...", "البحث عن ترجمة على الإنترنت..."},
    {"lightplay::ui::MainWindow", "Realtime mode: analysing ahead of playback", "الوضع الفوري: جارٍ التحليل قبل التشغيل"},
    {"lightplay::ui::MainWindow", "Realtime mode needs a local file; live streams are protected by the fixed ceiling only", "الوضع الفوري يحتاج ملفًا محليًا؛ البث المباشر محمي بالسقف الثابت فقط"},
    {"lightplay::ui::MainWindow", "Downloading yt-dlp %1 for web streams (one time)...", "جارٍ تنزيل yt-dlp %1 لبث الويب (مرة واحدة)..."},
    {"lightplay::ui::MainWindow", "Could not download yt-dlp: %1", "تعذّر تنزيل yt-dlp: %1"},
    {"lightplay::ui::MainWindow", "Could not save yt-dlp download.", "تعذّر حفظ تنزيل yt-dlp."},
    {"lightplay::ui::MainWindow", "yt-dlp download failed SHA-256 verification and was deleted.", "فشل التحقق من بصمة SHA-256 لتنزيل yt-dlp فحُذف."},
    {"lightplay::ui::MainWindow", "yt-dlp %1 verified and ready", "تم التحقق من yt-dlp %1 وهو جاهز"},
    {"lightplay::ui::MainWindow", "Open a local video file first, then search for its subtitles online.", "افتح ملف فيديو محليًا أولًا، ثم ابحث عن ترجمته على الإنترنت."},
    {"lightplay::ui::MainWindow", "OpenSubtitles API key", "مفتاح واجهة OpenSubtitles"},
    {"lightplay::ui::MainWindow", "Paste your free OpenSubtitles API consumer key (opensubtitles.com, API consumers page). It is stored only in LightPlay settings.", "الصق مفتاح مستهلك واجهة OpenSubtitles المجاني (opensubtitles.com، صفحة مستهلكي الواجهة). يُحفظ فقط في إعدادات LightPlay."},
    {"lightplay::ui::MainWindow", "Searching subtitles online...", "جارٍ البحث عن الترجمة على الإنترنت..."},
    {"lightplay::ui::MainWindow", "Subtitle search failed: %1", "فشل البحث عن الترجمة: %1"},
    {"lightplay::ui::MainWindow", "No online subtitles found for this file.", "لم تُوجد ترجمة على الإنترنت لهذا الملف."},
    {"lightplay::ui::MainWindow", "Online subtitles", "ترجمة على الإنترنت"},
    {"lightplay::ui::MainWindow", "Choose a subtitle:", "اختر ترجمة:"},
    {"lightplay::ui::MainWindow", "Subtitle download failed: %1", "فشل تنزيل الترجمة: %1"},
    {"lightplay::ui::MainWindow", "no download link", "لا يوجد رابط تنزيل"},
    {"lightplay::ui::MainWindow", "Online subtitle loaded", "حُمّلت الترجمة من الإنترنت"},
    {"lightplay::ui::MainWindow", "&Tools", "&أدوات"},
    {"lightplay::ui::MainWindow", "A conversion is already running", "يوجد تحويل يعمل بالفعل"},
    {"lightplay::ui::MainWindow", "Add at least two local files to the playlist first.", "أضف ملفين محليين على الأقل إلى قائمة التشغيل أولًا."},
    {"lightplay::ui::MainWindow", "Cancel", "إلغاء"},
    {"lightplay::ui::MainWindow", "Conversion cancelled", "أُلغي التحويل"},
    {"lightplay::ui::MainWindow", "Conversion finished: %1", "انتهى التحويل: %1"},
    {"lightplay::ui::MainWindow", "Convert to MKV (H.265)...", "تحويل إلى MKV (H.265)..."},
    {"lightplay::ui::MainWindow", "Convert to MP4 (H.264)...", "تحويل إلى MP4 (H.264)..."},
    {"lightplay::ui::MainWindow", "Convert to WebM (VP9)...", "تحويل إلى WebM (VP9)..."},
    {"lightplay::ui::MainWindow", "Converting... %1%", "جارٍ التحويل... %1٪"},
    {"lightplay::ui::MainWindow", "End (seconds, 0 = to the end):", "النهاية (بالثواني، 0 = حتى النهاية):"},
    {"lightplay::ui::MainWindow", "Extract audio as MP3...", "استخراج الصوت MP3..."},
    {"lightplay::ui::MainWindow", "Make GIF clip...", "إنشاء مقطع GIF..."},
    {"lightplay::ui::MainWindow", "Media files (*%1)", "ملفات الوسائط (*%1)"},
    {"lightplay::ui::MainWindow", "Merge playlist files into one MKV...", "دمج ملفات قائمة التشغيل في MKV واحد..."},
    {"lightplay::ui::MainWindow", "Open a local file first.", "افتح ملفًا محليًا أولًا."},
    {"lightplay::ui::MainWindow", "Save converted file", "حفظ الملف المحوَّل"},
    {"lightplay::ui::MainWindow", "Start (seconds):", "البداية (بالثواني):"},
    {"lightplay::ui::MainWindow", "This conversion is not possible: %1", "هذا التحويل غير ممكن: %1"},
    {"lightplay::ui::MainWindow", "Trim", "قص"},
    {"lightplay::ui::MainWindow", "Trim clip (fast, keyframe cut)...", "قص مقطع (سريع، عند إطار مفتاحي)..."},
    {"lightplay::ui::MainWindow", "Conversion failed. The encoder for this format may be missing in this build.", "فشل التحويل. قد يكون مرمّز هذا التنسيق غير موجود في هذه النسخة."},
    {"lightplay::ui::MainWindow", "Archive: %1 media file(s) added", "الأرشيف: أُضيف %1 ملف وسائط"},
    {"lightplay::ui::MainWindow", "No playable media found in archive: %1", "لا توجد وسائط قابلة للتشغيل في الأرشيف: %1"},
    {"lightplay::ui::MainWindow", "Encrypted archive entries are skipped", "تُتخطى عناصر الأرشيف المشفرة"},
    {"lightplay::ui::MainWindow", "Theme", "السمة"},
    {"lightplay::ui::MainWindow", "Dark", "داكنة"},
    {"lightplay::ui::MainWindow", "Light", "فاتحة"},
    {"lightplay::ui::AudioSettingsPanel", "Optional sound effects", "مؤثرات صوتية اختيارية"},
    {"lightplay::ui::AudioSettingsPanel", "Bass", "الجهير (باس)"},
    {"lightplay::ui::AudioSettingsPanel", "Stereo widener", "توسيع الستيريو"},
    {"lightplay::player::MpvPlayer", "Audio scan failed for: %1", "فشل مسح الصوت للملف: %1"},
    {"lightplay::ui::AudioSettingsPanel", "Pre-analyse whole file first (no scream ever reaches you)", "تحليل الملف كاملًا أولًا (لن يصلك أي صراخ أبدًا)"},
    {"lightplay::ui::MainWindow", "Analysing audio... %1%", "جارٍ تحليل الصوت... %1٪"},
    {"lightplay::ui::MainWindow", "Auto-detect", "اكتشاف تلقائي"},
    {"lightplay::ui::MainWindow", "Force Windows-1256 (Arabic)", "فرض Windows-1256 (العربية)"},
    {"lightplay::ui::MainWindow", "HTTP proxy URL (empty = no proxy):", "رابط وكيل HTTP (فارغ = بلا وكيل):"},
    {"lightplay::ui::MainWindow", "Pre-analysis needs a local file with known duration", "التحليل المسبق يحتاج ملفًا محليًا معلوم المدة"},
    {"lightplay::ui::MainWindow", "Pre-analysis ready: %1 loud section(s) tamed", "التحليل المسبق جاهز: رُوّض %1 مقطع عالٍ"},
    {"lightplay::ui::MainWindow", "Proxy must start with http://, https:// or socks5://", "يجب أن يبدأ الوكيل بـ http:// أو https:// أو socks5://"},
    {"lightplay::ui::MainWindow", "Proxy off", "الوكيل متوقف"},
    {"lightplay::ui::MainWindow", "Proxy set (applies to newly opened streams)", "عُيّن الوكيل (يسري على البثوث المفتوحة حديثًا)"},
    {"lightplay::ui::MainWindow", "Proxy settings", "إعدادات الوكيل"},
    {"lightplay::ui::MainWindow", "Proxy settings...", "إعدادات الوكيل..."},
    {"lightplay::ui::MainWindow", "Subtitle encoding", "ترميز الترجمة"},
    {"lightplay::ui::MainWindow", "Subtitle encoding: %1 (reload subtitle to apply)", "ترميز الترجمة: %1 (أعد تحميل الترجمة للتطبيق)"},
    {"lightplay::ui::MainWindow", "Windows-1256 (Arabic)", "Windows-1256 (العربية)"},
    {"lightplay::ui::MainWindow", "Audio scan failed for: %1", "فشل مسح الصوت للملف: %1"},
    {"lightplay::ui::MainWindow", "Enable pre-analysis to see the real waveform", "فعّل التحليل المسبق لرؤية الموجة الصوتية الحقيقية"},
    {"QObject", "Fast, lightweight Windows 10 video player with precise audio control and a fixed sound ceiling.", "مشغّل فيديو سريع وخفيف لويندوز 10، بتحكّم دقيق في الصوت وسقف صوت ثابت."},
    {"QObject", "Media file or stream URL to open.", "ملف وسائط أو رابط بث لفتحه."},
    {"QObject", "Open a separate instance instead of forwarding to the running one.", "فتح نسخة منفصلة بدل تمرير الملف إلى النسخة العاملة."},
    {"lightplay::player::MpvPlayer", "Could not open: %1", "تعذّر الفتح: %1"},
    {"lightplay::player::MpvPlayer", "Player is not initialised.", "المشغّل غير مهيّأ."},
    {"lightplay::player::MpvPlayer", "This build was compiled without libmpv support.", "هذه النسخة بُنيت دون دعم libmpv."},
    {"lightplay::player::MpvPlayer", "libmpv could not be loaded: %1", "تعذّر تحميل libmpv: %1"},
    {"lightplay::player::MpvPlayer", "libmpv is missing required client API symbols.", "تنقص libmpv رموز واجهة العميل المطلوبة."},
    {"lightplay::player::MpvPlayer", "mpv_create failed.", "فشل mpv_create."},
    {"lightplay::player::MpvPlayer", "mpv_initialize failed.", "فشل mpv_initialize."},
    {"lightplay::ui::AudioSettingsPanel", "%1 Hz", "%1 هرتز"},
    {"lightplay::ui::AudioSettingsPanel", "Anti-shouting", "منع الصراخ والزعيق"},
    {"lightplay::ui::AudioSettingsPanel", "Ceiling level", "مستوى السقف"},
    {"lightplay::ui::AudioSettingsPanel", "Dialogue boost", "تعزيز الحوار"},
    {"lightplay::ui::AudioSettingsPanel", "Enable equalizer", "تفعيل المعادل الصوتي"},
    {"lightplay::ui::AudioSettingsPanel", "Equalizer", "المعادل الصوتي"},
    {"lightplay::ui::AudioSettingsPanel", "Fixed sound ceiling: loud audio never exceeds this level", "سقف صوت ثابت: لا يتجاوز الصوت العالي هذا المستوى أبدًا"},
    {"lightplay::ui::AudioSettingsPanel", "Levelling: tame screams, shouting and fight scenes", "موازنة الصوت: ترويض الصراخ والزعيق ومشاهد الشجار"},
    {"lightplay::ui::MainWindow", "%1 +5", "%1 +5"},
    {"lightplay::ui::MainWindow", "%1 -5", "%1 -5"},
    {"lightplay::ui::MainWindow", "%1%", "%1٪"},
    {"lightplay::ui::MainWindow", "%1: %2", "%1: %2"},
    {"lightplay::ui::MainWindow", "%1x", "%1×"},
    {"lightplay::ui::MainWindow", "&Audio", "&الصوت"},
    {"lightplay::ui::MainWindow", "&File", "&ملف"},
    {"lightplay::ui::MainWindow", "&Open file(s)...", "&فتح ملف (ملفات)..."},
    {"lightplay::ui::MainWindow", "&Playback", "&التشغيل"},
    {"lightplay::ui::MainWindow", "&Quit", "&إنهاء"},
    {"lightplay::ui::MainWindow", "&Subtitles", "الترجمة"},
    {"lightplay::ui::MainWindow", "&Video", "&الفيديو"},
    {"lightplay::ui::MainWindow", "&View", "&عرض"},
    {"lightplay::ui::MainWindow", "(empty)", "(فارغ)"},
    {"lightplay::ui::MainWindow", "+10s", "+10 ث"},
    {"lightplay::ui::MainWindow", "-10s", "-10 ث"},
    {"lightplay::ui::MainWindow", ">|", ">|"},
    {"lightplay::ui::MainWindow", "A-B loop start: %1", "بداية تكرار A-B: %1"},
    {"lightplay::ui::MainWindow", "A-B loop: %1 - %2", "تكرار A-B: %1 - %2"},
    {"lightplay::ui::MainWindow", "A-B loop: clear", "تكرار A-B: مسح"},
    {"lightplay::ui::MainWindow", "A-B loop: set point", "تكرار A-B: تعيين نقطة"},
    {"lightplay::ui::MainWindow", "Add files", "إضافة ملفات"},
    {"lightplay::ui::MainWindow", "Add folder", "إضافة مجلد"},
    {"lightplay::ui::MainWindow", "Add media files", "إضافة ملفات وسائط"},
    {"lightplay::ui::MainWindow", "Added %1 files from folder", "أُضيف %1 ملف من المجلد"},
    {"lightplay::ui::MainWindow", "Always on top", "دائمًا في المقدمة"},
    {"lightplay::ui::MainWindow", "Apply style to ASS subtitles", "تطبيق النمط على ترجمة ASS"},
    {"lightplay::ui::MainWindow", "Aspect ratio", "نسبة أبعاد الصورة"},
    {"lightplay::ui::MainWindow", "Audio delay +0.1 s", "تأخير الصوت +0.1 ثانية"},
    {"lightplay::ui::MainWindow", "Audio delay -0.1 s", "تأخير الصوت -0.1 ثانية"},
    {"lightplay::ui::MainWindow", "Audio delay reset", "إعادة تعيين تأخير الصوت"},
    {"lightplay::ui::MainWindow", "Audio delay: %1 s", "تأخير الصوت: %1 ثانية"},
    {"lightplay::ui::MainWindow", "Audio settings panel", "لوحة إعدادات الصوت"},
    {"lightplay::ui::MainWindow", "Audio track", "المسار الصوتي"},
    {"lightplay::ui::MainWindow", "Auto (system)", "تلقائي (النظام)"},
    {"lightplay::ui::MainWindow", "Bold text", "نص عريض"},
    {"lightplay::ui::MainWindow", "Borderless window", "نافذة بلا إطار"},
    {"lightplay::ui::MainWindow", "Brightness", "السطوع"},
    {"lightplay::ui::MainWindow", "Clear", "مسح"},
    {"lightplay::ui::MainWindow", "Clear recent files", "مسح الملفات الأخيرة"},
    {"lightplay::ui::MainWindow", "Contrast", "التباين"},
    {"lightplay::ui::MainWindow", "Could not read playlist: %1", "تعذّرت قراءة قائمة التشغيل: %1"},
    {"lightplay::ui::MainWindow", "Could not write playlist: %1", "تعذّرت كتابة قائمة التشغيل: %1"},
    {"lightplay::ui::MainWindow", "Cyan", "سماوي"},
    {"lightplay::ui::MainWindow", "Default", "افتراضي"},
    {"lightplay::ui::MainWindow", "Deinterlace", "إزالة التشابك"},
    {"lightplay::ui::MainWindow", "End of playlist", "انتهت قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "Flip horizontal (mirror)", "قلب أفقي (مرآة)"},
    {"lightplay::ui::MainWindow", "Flip vertical", "قلب رأسي"},
    {"lightplay::ui::MainWindow", "Font...", "الخط..."},
    {"lightplay::ui::MainWindow", "Frame step", "خطوة إطار للأمام"},
    {"lightplay::ui::MainWindow", "Frame step back", "خطوة إطار للخلف"},
    {"lightplay::ui::MainWindow", "Full", "كاملة"},
    {"lightplay::ui::MainWindow", "Fullscreen", "ملء الشاشة"},
    {"lightplay::ui::MainWindow", "Fullscreen (F)", "ملء الشاشة (F)"},
    {"lightplay::ui::MainWindow", "Gamma", "غاما"},
    {"lightplay::ui::MainWindow", "Green", "أخضر"},
    {"lightplay::ui::MainWindow", "Language", "اللغة"},
    {"lightplay::ui::MainWindow", "Language will change after restarting LightPlay.", "ستتغيّر اللغة بعد إعادة تشغيل LightPlay."},
    {"lightplay::ui::MainWindow", "LightPlay", "LightPlay"},
    {"lightplay::ui::MainWindow", "LightPlay — %1", "LightPlay — %1"},
    {"lightplay::ui::MainWindow", "Load playlist", "تحميل قائمة تشغيل"},
    {"lightplay::ui::MainWindow", "Load playlist...", "تحميل قائمة تشغيل..."},
    {"lightplay::ui::MainWindow", "Load subtitle file", "تحميل ملف ترجمة"},
    {"lightplay::ui::MainWindow", "Load subtitle file...", "تحميل ملف ترجمة..."},
    {"lightplay::ui::MainWindow", "Loop current file", "تكرار الملف الحالي"},
    {"lightplay::ui::MainWindow", "Loop playlist", "تكرار قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "M3U playlist (*.m3u8 *.m3u)", "قائمة تشغيل M3U (*.m3u8 *.m3u)"},
    {"lightplay::ui::MainWindow", "Media files (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac *.wav *.m3u *.m3u8 *.pls *.zip *.rar *.7z);;All files (*)", "ملفات الوسائط (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac *.wav *.m3u *.m3u8 *.pls);;كل الملفات (*)"},
    {"lightplay::ui::MainWindow", "Media files (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac *.wav);;Playlists (*.m3u *.m3u8 *.pls);;All files (*)", "ملفات الوسائط (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac *.wav);;قوائم التشغيل (*.m3u *.m3u8 *.pls);;كل الملفات (*)"},
    {"lightplay::ui::MainWindow", "Mini mode", "الوضع المصغّر"},
    {"lightplay::ui::MainWindow", "Mini mode (View menu or Esc to exit)", "الوضع المصغّر (قائمة عرض أو Esc للخروج)"},
    {"lightplay::ui::MainWindow", "Mirror on (uses extra CPU while active)", "المرآة مفعّلة (تستهلك معالجًا إضافيًا أثناء عملها)"},
    {"lightplay::ui::MainWindow", "Move subtitles down", "تحريك الترجمة لأسفل"},
    {"lightplay::ui::MainWindow", "Move subtitles up", "تحريك الترجمة لأعلى"},
    {"lightplay::ui::MainWindow", "Mute", "كتم الصوت"},
    {"lightplay::ui::MainWindow", "Next", "التالي"},
    {"lightplay::ui::MainWindow", "Next chapter", "الفصل التالي"},
    {"lightplay::ui::MainWindow", "Next in playlist", "التالي في قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "No media files found in %1", "لم يُعثر على ملفات وسائط في %1"},
    {"lightplay::ui::MainWindow", "OK", "حسنًا"},
    {"lightplay::ui::MainWindow", "Off", "إيقاف"},
    {"lightplay::ui::MainWindow", "Open &URL / stream...", "فتح &رابط / بث..."},
    {"lightplay::ui::MainWindow", "Open &folder...", "فتح &مجلد..."},
    {"lightplay::ui::MainWindow", "Open URL", "فتح رابط"},
    {"lightplay::ui::MainWindow", "Open folder", "فتح مجلد"},
    {"lightplay::ui::MainWindow", "Open media file", "فتح ملف وسائط"},
    {"lightplay::ui::MainWindow", "Orange", "برتقالي"},
    {"lightplay::ui::MainWindow", "Outline thicker", "إطار أسمك"},
    {"lightplay::ui::MainWindow", "Outline thinner", "إطار أرفع"},
    {"lightplay::ui::MainWindow", "PNG image (*.png);;JPEG image (*.jpg)", "صورة PNG (*.png);;صورة JPEG (*.jpg)"},
    {"lightplay::ui::MainWindow", "Pause", "إيقاف مؤقت"},
    {"lightplay::ui::MainWindow", "Play", "تشغيل"},
    {"lightplay::ui::MainWindow", "Play / pause", "تشغيل / إيقاف مؤقت"},
    {"lightplay::ui::MainWindow", "Playback speed", "سرعة التشغيل"},
    {"lightplay::ui::MainWindow", "Playback statistics", "إحصائيات التشغيل"},
    {"lightplay::ui::MainWindow", "Playing: %1", "يُشغَّل الآن: %1"},
    {"lightplay::ui::MainWindow", "Playlist", "قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "Playlist is empty: %1", "قائمة التشغيل فارغة: %1"},
    {"lightplay::ui::MainWindow", "Playlist saved: %1", "حُفظت قائمة التشغيل: %1"},
    {"lightplay::ui::MainWindow", "Playlists (*.m3u *.m3u8 *.pls);;All files (*)", "قوائم التشغيل (*.m3u *.m3u8 *.pls);;كل الملفات (*)"},
    {"lightplay::ui::MainWindow", "Previous", "السابق"},
    {"lightplay::ui::MainWindow", "Previous chapter", "الفصل السابق"},
    {"lightplay::ui::MainWindow", "Previous in playlist", "السابق في قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "Ready", "جاهز"},
    {"lightplay::ui::MainWindow", "Recent files", "الملفات الأخيرة"},
    {"lightplay::ui::MainWindow", "Remove", "إزالة"},
    {"lightplay::ui::MainWindow", "Reset rotation", "إعادة تعيين التدوير"},
    {"lightplay::ui::MainWindow", "Reset style", "إعادة تعيين النمط"},
    {"lightplay::ui::MainWindow", "Reset video adjustments", "إعادة تعيين تعديلات الفيديو"},
    {"lightplay::ui::MainWindow", "Resumed at %1", "استُؤنف من %1"},
    {"lightplay::ui::MainWindow", "Rotate 90 degrees", "تدوير 90 درجة"},
    {"lightplay::ui::MainWindow", "Saturation", "تشبّع الألوان"},
    {"lightplay::ui::MainWindow", "Save playlist", "حفظ قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "Save playlist...", "حفظ قائمة التشغيل..."},
    {"lightplay::ui::MainWindow", "Save screenshot", "حفظ لقطة الشاشة"},
    {"lightplay::ui::MainWindow", "Screenshot failed (no video?).", "فشلت لقطة الشاشة (لا يوجد فيديو؟)."},
    {"lightplay::ui::MainWindow", "Screenshot saved: %1", "حُفظت لقطة الشاشة: %1"},
    {"lightplay::ui::MainWindow", "Second subtitle track", "مسار الترجمة الثاني"},
    {"lightplay::ui::MainWindow", "Show audio &waveform", "إظهار الموجة الصوتية"},
    {"lightplay::ui::MainWindow", "Show subtitles", "إظهار الترجمة"},
    {"lightplay::ui::MainWindow", "Shuffle playlist", "خلط قائمة التشغيل"},
    {"lightplay::ui::MainWindow", "Speed: %1x", "السرعة: %1×"},
    {"lightplay::ui::MainWindow", "Stop", "إيقاف"},
    {"lightplay::ui::MainWindow", "Stream or page URL:", "رابط البث أو الصفحة:"},
    {"lightplay::ui::MainWindow", "Subtitle delay +0.1 s", "تأخير الترجمة +0.1 ثانية"},
    {"lightplay::ui::MainWindow", "Subtitle delay -0.1 s", "تأخير الترجمة -0.1 ثانية"},
    {"lightplay::ui::MainWindow", "Subtitle delay reset", "إعادة تعيين تأخير الترجمة"},
    {"lightplay::ui::MainWindow", "Subtitle delay: %1 s", "تأخير الترجمة: %1 ثانية"},
    {"lightplay::ui::MainWindow", "Subtitle font", "خط الترجمة"},
    {"lightplay::ui::MainWindow", "Subtitle font: %1", "خط الترجمة: %1"},
    {"lightplay::ui::MainWindow", "Subtitle outline: %1", "إطار الترجمة: %1"},
    {"lightplay::ui::MainWindow", "Subtitle size +", "حجم الترجمة +"},
    {"lightplay::ui::MainWindow", "Subtitle size -", "حجم الترجمة -"},
    {"lightplay::ui::MainWindow", "Subtitle style", "نمط الترجمة"},
    {"lightplay::ui::MainWindow", "Subtitle style reset", "أُعيد تعيين نمط الترجمة"},
    {"lightplay::ui::MainWindow", "Subtitle track", "مسار الترجمة"},
    {"lightplay::ui::MainWindow", "Subtitles (*.srt *.ass *.ssa *.vtt *.smi *.sub);;All files (*)", "ملفات الترجمة (*.srt *.ass *.ssa *.vtt *.smi *.sub);;كل الملفات (*)"},
    {"lightplay::ui::MainWindow", "Take screenshot", "أخذ لقطة شاشة"},
    {"lightplay::ui::MainWindow", "Text colour", "لون النص"},
    {"lightplay::ui::MainWindow", "The playback engine could not start.\n%1", "تعذّر بدء محرّك التشغيل.\n%1"},
    {"lightplay::ui::MainWindow", "Track %1", "المسار %1"},
    {"lightplay::ui::MainWindow", "Unmute", "إلغاء كتم الصوت"},
    {"lightplay::ui::MainWindow", "Volume", "مستوى الصوت"},
    {"lightplay::ui::MainWindow", "White", "أبيض"},
    {"lightplay::ui::MainWindow", "Window opacity", "شفافية النافذة"},
    {"lightplay::ui::MainWindow", "Yellow", "أصفر"},
    {"lightplay::ui::MainWindow", "|<", "|<"},
    {"lightplay::ui::WaveformWidget", "Audio waveform. Orange/red peaks are loud sections (screams, gunshots). Click to seek.", "الموجة الصوتية. القمم البرتقالية/الحمراء مقاطع عالية الصوت (صراخ، طلقات). انقر للانتقال."},
    {"lightplay::ui::WaveformWidget", "Waveform appears here when enabled", "تظهر الموجة الصوتية هنا عند تفعيلها"},
};

QString savedLanguageCode() {
    return QSettings()
        .value(QStringLiteral("ui/language"), QStringLiteral("auto"))
        .toString();
}

}  // namespace

QString ArabicTranslator::translate(const char* context,
                                    const char* sourceText,
                                    const char* /*disambiguation*/,
                                    int /*n*/) const {
    if (context == nullptr || sourceText == nullptr) {
        return QString();
    }
    for (const Entry& entry : kEntries) {
        if (std::strcmp(entry.context, context) == 0 &&
            std::strcmp(entry.source, sourceText) == 0) {
            return QString::fromUtf8(entry.arabic);
        }
    }
    return QString();  // fall back to the English source text
}

bool arabicUiSelected() {
    const QString code = savedLanguageCode();
    if (code == QStringLiteral("ar")) {
        return true;
    }
    if (code == QStringLiteral("en")) {
        return false;
    }
    return QLocale().language() == QLocale::Arabic;
}

bool rtlLayoutSelected() {
    const QString code = savedLanguageCode();
    if (code == QStringLiteral("ar")) {
        return true;
    }
    if (code == QStringLiteral("en")) {
        return false;
    }
    // Auto: mirror for Arabic and any other RTL system locale.
    return QLocale().textDirection() == Qt::RightToLeft;
}

}  // namespace lightplay::ui
