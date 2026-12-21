// UI languages of Dateien: English (default), German, Russian, Chinese (Simplified), Hindi and
// Arabic, chosen with the settings.ini key `language` (en | de | ru | zh | hi | ar). Sizes,
// dates and counts are formatted for en-US, de-DE, ru-RU, zh-CN, hi-IN and ar-SA.
use std::sync::atomic::{AtomicU8, Ordering};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Lang {
    En,
    De,
    Ru,
    Zh,
    Hi,
    Ar,
}

static LANG: AtomicU8 = AtomicU8::new(0);

pub fn lang() -> Lang {
    match LANG.load(Ordering::Relaxed) {
        1 => Lang::De,
        2 => Lang::Ru,
        3 => Lang::Zh,
        4 => Lang::Hi,
        5 => Lang::Ar,
        _ => Lang::En,
    }
}

pub fn set_lang(l: Lang) {
    LANG.store(l as u8, Ordering::Relaxed);
}

/// The language from settings.ini (English when missing or unknown).
pub fn from_settings() -> Lang {
    match crate::theme::quasar_setting_str("language").unwrap_or_default().to_ascii_lowercase().as_str() {
        "de" => Lang::De,
        "ru" => Lang::Ru,
        "zh" => Lang::Zh,
        "hi" => Lang::Hi,
        "ar" => Lang::Ar,
        _ => Lang::En,
    }
}

/// BCP 47 locale used for text shaping, font fallback and formatting.
pub fn locale() -> &'static str {
    match lang() {
        Lang::En => "en-US",
        Lang::De => "de-DE",
        Lang::Ru => "ru-RU",
        Lang::Zh => "zh-CN",
        Lang::Hi => "hi-IN",
        Lang::Ar => "ar-SA",
    }
}

fn idx() -> usize {
    lang() as usize
}

/// UI strings. `{0}`, `{1}` are placeholders (see `f1`, `f2`).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum T {
    AppName,
    Favorites,
    Locations,
    Desktop,
    Downloads,
    Documents,
    Pictures,
    Music,
    Movies,
    ThisPc,
    Trash,
    NetworkDrive,
    New,
    Sort,
    View,
    Search,
    Back,
    Forward,
    Enclosing,
    Refresh,
    Cut,
    Copy,
    Paste,
    Rename,
    MoveToTrash,
    GetInfo,
    AsList,
    AsIcons,
    ColName,
    ColDate,
    ColAdded,
    ColKind,
    ColSize,
    ColWhere,
    Available,
    Loading,
    SelectedOf,
    CantOpen,
    Searching,
    NoResults,
    EmptyFolder,
    SearchIn,
    SearchTitle,
    Folders,
    DevicesDrives,
    FreeOf,
    Open,
    OpenNewWindow,
    OpenWith,
    Other,
    Duplicate,
    MakeAlias,
    CopyNamed,
    CopyItems,
    CopyPath,
    MoreOptions,
    NewFolder,
    NewFolderWithItems,
    NewFolderItemsName,
    NewTextDoc,
    Folder,
    TextDoc,
    PasteItem,
    ViewMenu,
    SortBy,
    Ascending,
    Descending,
    OpenTerminal,
    HiddenItems,
    Extensions,
    QuickLook,
    KeyDel,
    KeyCtrl,
    KeyShift,
    KeySpace,
    KindFile,
    KindExtFile,
    KindImage,
    KindAudio,
    KindVideo,
    KindArchive,
    KindText,
    KindCode,
    KindPdf,
    KindDoc,
    KindApp,
    KindAlias,
    CopySuffix,
    AliasSuffix,
    OpenWithApp,
    Close,
    Summarize,
    Summary,
    Summarizing,
    AiOffline,
    AiNoModel,
    AiFailed,
    Modified,
    PreviewCut,
    LocalDisk,
    UsbDrive,
    OpticalDrive,
    Today,
    Yesterday,
    Tags,
    TagRed,
    TagOrange,
    TagYellow,
    TagGreen,
    TagBlue,
    TagPurple,
    TagGrey,
    RenameTag,
    NoTagged,
    Markup,
    CopyText,
    Recents,
    NoRecents,
    ColOpened,
}

/// Translations in the order en, de, ru, zh, hi, ar.
fn row(t: T) -> [&'static str; 6] {
    use T::*;
    match t {
        AppName => ["Files", "Dateien", "Файлы", "文件", "फ़ाइलें", "الملفات"],
        Favorites => ["Favorites", "Favoriten", "Избранное", "个人收藏", "पसंदीदा", "المفضلة"],
        Locations => ["Locations", "Orte", "Места", "位置", "स्थान", "المواقع"],
        Desktop => ["Desktop", "Schreibtisch", "Рабочий стол", "桌面", "डेस्कटॉप", "سطح المكتب"],
        Downloads => ["Downloads", "Downloads", "Загрузки", "下载", "डाउनलोड", "التنزيلات"],
        Documents => ["Documents", "Dokumente", "Документы", "文稿", "दस्तावेज़", "المستندات"],
        Pictures => ["Pictures", "Bilder", "Изображения", "图片", "चित्र", "الصور"],
        Music => ["Music", "Musik", "Музыка", "音乐", "संगीत", "الموسيقى"],
        Movies => ["Movies", "Filme", "Фильмы", "影片", "फ़िल्में", "الأفلام"],
        ThisPc => ["This PC", "Dieser PC", "Этот компьютер", "此电脑", "यह PC", "هذا الكمبيوتر"],
        Trash => ["Trash", "Papierkorb", "Корзина", "废纸篓", "ट्रैश", "سلة المهملات"],
        NetworkDrive => ["Network Drive ({0})", "Netzlaufwerk ({0})", "Сетевой диск ({0})", "网络驱动器 ({0})", "नेटवर्क ड्राइव ({0})", "محرك أقراص شبكة ({0})"],
        New => ["New", "Neu", "Создать", "新建", "नया", "جديد"],
        Sort => ["Sort", "Sortieren", "Сортировка", "排序", "क्रम", "فرز"],
        View => ["View", "Anzeigen", "Вид", "显示", "दृश्य", "عرض"],
        Search => ["Search", "Suchen", "Поиск", "搜索", "खोजें", "بحث"],
        Back => ["Back", "Zurück", "Назад", "返回", "वापस", "رجوع"],
        Forward => ["Forward", "Vorwärts", "Вперед", "前进", "आगे", "تقدم"],
        Enclosing => ["Enclosing Folder", "Übergeordneter Ordner", "Папка уровнем выше", "上层文件夹", "मूल फ़ोल्डर", "المجلد الأصل"],
        Refresh => ["Refresh", "Aktualisieren", "Обновить", "刷新", "रीफ़्रेश करें", "تحديث"],
        Cut => ["Cut", "Ausschneiden", "Вырезать", "剪切", "काटें", "قص"],
        Copy => ["Copy", "Kopieren", "Скопировать", "拷贝", "कॉपी करें", "نسخ"],
        Paste => ["Paste", "Einsetzen", "Вставить", "粘贴", "पेस्ट करें", "لصق"],
        Rename => ["Rename", "Umbenennen", "Переименовать", "重新命名", "नाम बदलें", "إعادة تسمية"],
        MoveToTrash => ["Move to Trash", "In den Papierkorb legen", "Переместить в Корзину", "移到废纸篓", "ट्रैश में ले जाएँ", "نقل إلى سلة المهملات"],
        GetInfo => ["Get Info", "Informationen", "Свойства", "显示简介", "जानकारी देखें", "إظهار المعلومات"],
        AsList => ["as List", "Als Liste", "Список", "列表", "सूची के रूप में", "كقائمة"],
        AsIcons => ["as Icons", "Als Symbole", "Значки", "图标", "आइकॉन के रूप में", "كأيقونات"],
        ColName => ["Name", "Name", "Имя", "名称", "नाम", "الاسم"],
        ColDate => ["Date Modified", "Änderungsdatum", "Дата изменения", "修改日期", "संशोधन तिथि", "تاريخ التعديل"],
        ColAdded => ["Date Added", "Hinzugefügt am", "Дата добавления", "添加日期", "जोड़ने की तिथि", "تاريخ الإضافة"],
        ColKind => ["Kind", "Art", "Тип", "种类", "प्रकार", "النوع"],
        ColSize => ["Size", "Größe", "Размер", "大小", "आकार", "الحجم"],
        ColWhere => ["Location", "Ort", "Расположение", "位置", "स्थान", "الموقع"],
        Available => ["{0} available", "{0} verfügbar", "Доступно: {0}", "{0} 可用", "{0} उपलब्ध", "{0} متاح"],
        Loading => ["Loading…", "Wird geladen …", "Загрузка…", "正在载入…", "लोड हो रहा है…", "جارٍ التحميل…"],
        SelectedOf => ["{0} of {1} selected", "{0} von {1} ausgewählt", "Выбрано: {0} из {1}", "已选择 {0} 项（共 {1} 项）", "{1} में से {0} चयनित", "تم تحديد {0} من {1}"],
        CantOpen => ["The folder can’t be opened: {0}", "Ordner kann nicht geöffnet werden: {0}", "Не удается открыть папку: {0}", "无法打开文件夹：{0}", "फ़ोल्डर नहीं खुल सकता: {0}", "تعذر فتح المجلد: {0}"],
        Searching => ["Searching…", "Suche läuft …", "Поиск…", "正在搜索…", "खोज जारी है…", "جارٍ البحث…"],
        NoResults => ["No Results", "Keine Treffer", "Нет результатов", "无结果", "कोई परिणाम नहीं", "لا توجد نتائج"],
        EmptyFolder => ["This folder is empty.", "Dieser Ordner ist leer.", "Эта папка пуста.", "此文件夹为空。", "यह फ़ोल्डर खाली है।", "هذا المجلد فارغ."],
        SearchIn => ["Searching “{0}” in {1}", "Suche nach „{0}“ in {1}", "Поиск «{0}» в {1}", "在“{1}”中搜索“{0}”", "{1} में “{0}” की खोज", "البحث عن “{0}” في {1}"],
        SearchTitle => ["Search: {0}", "Suche: {0}", "Поиск: {0}", "搜索：{0}", "खोज: {0}", "بحث: {0}"],
        Folders => ["Folders", "Ordner", "Папки", "文件夹", "फ़ोल्डर", "المجلدات"],
        DevicesDrives => ["Devices and Drives", "Geräte und Laufwerke", "Устройства и диски", "设备和驱动器", "डिवाइस और ड्राइव", "الأجهزة ومحركات الأقراص"],
        FreeOf => ["{0} free of {1}", "{0} frei von {1}", "{0} свободно из {1}", "{0} 可用，共 {1}", "{1} में से {0} खाली", "{0} متاح من {1}"],
        Open => ["Open", "Öffnen", "Открыть", "打开", "खोलें", "فتح"],
        OpenNewWindow => ["Open in New Window", "In neuem Fenster öffnen", "Открыть в новом окне", "在新窗口中打开", "नई विंडो में खोलें", "فتح في نافذة جديدة"],
        OpenWith => ["Open With", "Öffnen mit", "Открыть в программе", "打开方式", "इसके साथ खोलें", "فتح باستخدام"],
        Other => ["Other…", "Andere …", "Другое…", "其他…", "अन्य…", "أخرى…"],
        Duplicate => ["Duplicate", "Duplizieren", "Дублировать", "复制", "डुप्लिकेट करें", "تكرار"],
        MakeAlias => ["Make Alias", "Alias erzeugen", "Создать псевдоним", "制作替身", "उपनाम बनाएँ", "إنشاء اسم مستعار"],
        CopyNamed => ["Copy “{0}”", "„{0}“ kopieren", "Скопировать «{0}»", "拷贝“{0}”", "“{0}” कॉपी करें", "نسخ “{0}”"],
        CopyItems => ["Copy {0} Items", "{0} Objekte kopieren", "Скопировать объекты ({0})", "拷贝 {0} 个项目", "{0} आइटम कॉपी करें", "نسخ العناصر ({0})"],
        CopyPath => ["Copy as Pathname", "Pfad kopieren", "Скопировать путь", "拷贝路径", "पथ कॉपी करें", "نسخ المسار"],
        MoreOptions => ["More Options…", "Weitere Optionen …", "Другие параметры…", "更多选项…", "अधिक विकल्प…", "مزيد من الخيارات…"],
        NewFolder => ["New Folder", "Neuer Ordner", "Новая папка", "新建文件夹", "नया फ़ोल्डर", "مجلد جديد"],
        NewFolderWithItems => ["New Folder with Selection ({0} Items)", "Neuer Ordner mit Auswahl ({0} Objekte)", "Новая папка с выбранным ({0})", "用所选项目新建文件夹（{0} 项）", "चयन के साथ नया फ़ोल्डर ({0} आइटम)", "مجلد جديد بالعناصر المحددة ({0})"],
        NewFolderItemsName => ["New Folder With Items", "Neuer Ordner mit Objekten", "Новая папка с объектами", "包含项目的新建文件夹", "आइटम वाला नया फ़ोल्डर", "مجلد جديد يحتوي على عناصر"],
        NewTextDoc => ["New Text Document", "Neues Textdokument", "Новый текстовый документ", "新建文本文稿", "नया टेक्स्ट दस्तावेज़", "مستند نصي جديد"],
        Folder => ["Folder", "Ordner", "Папка", "文件夹", "फ़ोल्डर", "مجلد"],
        TextDoc => ["Text Document", "Textdokument", "Текстовый документ", "文本文稿", "टेक्स्ट दस्तावेज़", "مستند نصي"],
        PasteItem => ["Paste Item", "Objekt einsetzen", "Вставить объект", "粘贴项目", "आइटम पेस्ट करें", "لصق العنصر"],
        ViewMenu => ["View", "Darstellung", "Вид", "显示方式", "दृश्य", "العرض"],
        SortBy => ["Sort By", "Sortieren nach", "Сортировать по", "排序方式", "इसके अनुसार क्रम", "فرز حسب"],
        Ascending => ["Ascending", "Aufsteigend", "По возрастанию", "升序", "आरोही", "تصاعدي"],
        Descending => ["Descending", "Absteigend", "По убыванию", "降序", "अवरोही", "تنازلي"],
        OpenTerminal => ["Open in Terminal", "Im Terminal öffnen", "Открыть в Терминале", "在终端中打开", "टर्मिनल में खोलें", "فتح في الطرفية"],
        HiddenItems => ["Hidden Items", "Ausgeblendete Objekte", "Скрытые объекты", "隐藏的项目", "छिपे हुए आइटम", "العناصر المخفية"],
        Extensions => ["Filename Extensions", "Dateinamenerweiterungen", "Расширения имен файлов", "文件扩展名", "फ़ाइलनाम एक्सटेंशन", "امتدادات أسماء الملفات"],
        QuickLook => ["Quick Look", "Übersicht", "Быстрый просмотр", "快速查看", "क्विक लुक", "نظرة سريعة"],
        KeyDel => ["Del", "Entf", "Del", "Del", "Del", "Del"],
        KeyCtrl => ["Ctrl", "Strg", "Ctrl", "Ctrl", "Ctrl", "Ctrl"],
        KeyShift => ["Shift", "Umschalt", "Shift", "Shift", "Shift", "Shift"],
        KeySpace => ["Space", "Leertaste", "Пробел", "空格键", "Space", "مسافة"],
        KindFile => ["File", "Datei", "Файл", "文件", "फ़ाइल", "ملف"],
        KindExtFile => ["{0} file", "{0}-Datei", "Файл {0}", "{0} 文件", "{0} फ़ाइल", "ملف {0}"],
        KindImage => ["{0} image", "{0}-Bild", "Изображение {0}", "{0} 图像", "{0} छवि", "صورة {0}"],
        KindAudio => ["{0} audio", "{0}-Audio", "Аудио {0}", "{0} 音频", "{0} ऑडियो", "صوت {0}"],
        KindVideo => ["{0} movie", "{0}-Video", "Видео {0}", "{0} 影片", "{0} वीडियो", "فيديو {0}"],
        KindArchive => ["{0} archive", "{0}-Archiv", "Архив {0}", "{0} 归档", "{0} आर्काइव", "أرشيف {0}"],
        KindText => ["Plain Text", "Reiner Text", "Простой текст", "纯文本", "सादा टेक्स्ट", "نص عادي"],
        KindCode => ["{0} source", "{0}-Quelltext", "Исходный код {0}", "{0} 源代码", "{0} सोर्स कोड", "شيفرة مصدر {0}"],
        KindPdf => ["PDF document", "PDF-Dokument", "Документ PDF", "PDF 文稿", "PDF दस्तावेज़", "مستند PDF"],
        KindDoc => ["{0} document", "{0}-Dokument", "Документ {0}", "{0} 文稿", "{0} दस्तावेज़", "مستند {0}"],
        KindApp => ["Application", "Programm", "Программа", "应用程序", "ऐप्लिकेशन", "تطبيق"],
        KindAlias => ["Alias", "Alias", "Псевдоним", "替身", "उपनाम", "اسم مستعار"],
        CopySuffix => ["copy", "Kopie", "копия", "副本", "प्रतिलिपि", "نسخة"],
        AliasSuffix => ["alias", "Alias", "псевдоним", "替身", "उपनाम", "اسم مستعار"],
        OpenWithApp => ["Open with {0}", "Mit {0} öffnen", "Открыть в {0}", "用“{0}”打开", "{0} से खोलें", "فتح باستخدام {0}"],
        Close => ["Close", "Schließen", "Закрыть", "关闭", "बंद करें", "إغلاق"],
        Summarize => ["Summarize", "Zusammenfassen", "Кратко", "总结", "सारांश बनाएँ", "تلخيص"],
        Summary => ["Summary", "Zusammenfassung", "Краткое содержание", "摘要", "सारांश", "الملخص"],
        Summarizing => ["Summarizing…", "Wird zusammengefasst …", "Создание сводки…", "正在总结…", "सारांश बन रहा है…", "جارٍ التلخيص…"],
        AiOffline => ["The local AI (Ollama) is not available.", "Die lokale KI (Ollama) ist nicht erreichbar.", "Локальный ИИ (Ollama) недоступен.", "本地 AI（Ollama）不可用。", "स्थानीय AI (Ollama) उपलब्ध नहीं है।", "الذكاء الاصطناعي المحلي (Ollama) غير متاح."],
        AiNoModel => ["The model “{0}” is not installed in Ollama.", "Das Modell „{0}“ ist in Ollama nicht installiert.", "Модель «{0}» не установлена в Ollama.", "Ollama 中未安装模型“{0}”。", "मॉडल “{0}” Ollama में इंस्टॉल नहीं है।", "النموذج “{0}” غير مثبت في Ollama."],
        AiFailed => ["Summary failed: {0}", "Zusammenfassung fehlgeschlagen: {0}", "Не удалось создать сводку: {0}", "总结失败：{0}", "सारांश विफल: {0}", "فشل التلخيص: {0}"],
        Modified => ["Modified {0}", "Geändert: {0}", "Изменено: {0}", "修改时间：{0}", "संशोधित: {0}", "تاريخ التعديل: {0}"],
        PreviewCut => ["Only the first {0} are shown.", "Nur die ersten {0} werden angezeigt.", "Показаны только первые {0}.", "仅显示前 {0}。", "केवल पहले {0} दिखाए गए हैं।", "يتم عرض أول {0} فقط."],
        LocalDisk => ["Local Disk", "Lokaler Datenträger", "Локальный диск", "本地磁盘", "लोकल डिस्क", "قرص محلي"],
        UsbDrive => ["USB Drive", "USB-Laufwerk", "USB-накопитель", "U 盘", "USB ड्राइव", "محرك USB"],
        OpticalDrive => ["CD Drive", "CD-Laufwerk", "CD-дисковод", "CD 驱动器", "CD ड्राइव", "محرك أقراص مضغوطة"],
        Today => ["Today", "Heute", "Сегодня", "今天", "आज", "اليوم"],
        Yesterday => ["Yesterday", "Gestern", "Вчера", "昨天", "कल", "أمس"],
        ColOpened => ["Last Opened", "Zuletzt geöffnet", "Последнее открытие", "上次打开时间", "आख़िरी बार खोला", "آخر فتح"],
        Recents => ["Recents", "Zuletzt benutzt", "Недавние", "最近使用", "हाल के", "الأخيرة"],
        NoRecents => ["No recently opened files.", "Keine zuletzt geöffneten Dateien.", "Нет недавно открытых файлов.", "没有最近打开的文件。", "हाल में खोली गई कोई फ़ाइल नहीं।", "لا توجد ملفات مفتوحة مؤخرًا."],
        Markup => ["Markup", "Markieren", "Разметка", "标记", "मार्कअप", "التعليق التوضيحي"],
        CopyText => ["Copy Text", "Text kopieren", "Копировать текст", "拷贝文本", "टेक्स्ट कॉपी करें", "نسخ النص"],
        Tags => ["Tags", "Tags", "Теги", "标签", "टैग", "الوسوم"],
        TagRed => ["Red", "Rot", "Красный", "红色", "लाल", "أحمر"],
        TagOrange => ["Orange", "Orange", "Оранжевый", "橙色", "नारंगी", "برتقالي"],
        TagYellow => ["Yellow", "Gelb", "Жёлтый", "黄色", "पीला", "أصفر"],
        TagGreen => ["Green", "Grün", "Зелёный", "绿色", "हरा", "أخضر"],
        TagBlue => ["Blue", "Blau", "Синий", "蓝色", "नीला", "أزرق"],
        TagPurple => ["Purple", "Lila", "Фиолетовый", "紫色", "बैंगनी", "بنفسجي"],
        TagGrey => ["Grey", "Grau", "Серый", "灰色", "धूसर", "رمادي"],
        RenameTag => ["Rename Tag", "Tag umbenennen", "Переименовать тег", "重命名标签", "टैग का नाम बदलें", "إعادة تسمية الوسم"],
        NoTagged => ["Nothing has this tag yet. Right-click a file or folder and choose Tags.", "Noch nichts hat dieses Tag. Rechtsklick auf eine Datei oder einen Ordner und Tags wählen.", "С этим тегом пока ничего нет. Нажмите правой кнопкой на файл или папку и выберите «Теги».", "还没有项目带有此标签。右键点按文件或文件夹并选择“标签”。", "इस टैग वाला अभी कुछ नहीं है। किसी फ़ाइल या फ़ोल्डर पर राइट-क्लिक करके टैग चुनें।", "لا يوجد شيء بهذا الوسم بعد. انقر بزر الماوس الأيمن على ملف أو مجلد واختر الوسوم."],
    }
}

pub fn tr(t: T) -> &'static str {
    row(t)[idx()]
}

pub fn f1(t: T, a: &str) -> String {
    tr(t).replace("{0}", a)
}

pub fn f2(t: T, a: &str, b: &str) -> String {
    tr(t).replace("{0}", a).replace("{1}", b)
}

/// Separator between parts of one status line.
pub fn comma() -> &'static str {
    match lang() {
        Lang::Ar => "، ",
        Lang::Zh => "，",
        _ => ", ",
    }
}

/// Shortcut text: "Ctrl+X" / "Strg+X" ...
pub fn key(s: &str) -> String {
    s.replace("Ctrl", tr(T::KeyCtrl)).replace("Shift", tr(T::KeyShift)).replace("Del", tr(T::KeyDel)).replace("Space", tr(T::KeySpace))
}

// ---- Numbers ------------------------------------------------------------------------

fn arabic_digits(s: &str) -> String {
    s.chars().map(|c| if c.is_ascii_digit() { char::from_u32(0x0660 + (c as u32 - '0' as u32)).unwrap_or(c) } else { c }).collect()
}

/// Locale digits (Arabic-Indic for ar-SA).
pub fn digits(s: &str) -> String {
    if lang() == Lang::Ar {
        arabic_digits(s)
    } else {
        s.to_string()
    }
}

/// Integer with the locale's grouping.
pub fn int(n: u64) -> String {
    let raw = n.to_string();
    let sep = match lang() {
        Lang::De => ".",
        Lang::Ru => "\u{00A0}",
        Lang::Ar => "\u{066C}",
        _ => ",",
    };
    let mut out = String::new();
    let b = raw.as_bytes();
    if lang() == Lang::Hi && raw.len() > 3 {
        // Indian grouping: 12,34,567
        let (head, tail) = raw.split_at(raw.len() - 3);
        let hb = head.as_bytes();
        for (i, c) in hb.iter().enumerate() {
            if i > 0 && (hb.len() - i) % 2 == 0 {
                out.push(',');
            }
            out.push(*c as char);
        }
        out.push(',');
        out.push_str(tail);
        return out;
    }
    for (i, c) in b.iter().enumerate() {
        if i > 0 && (b.len() - i) % 3 == 0 {
            out.push_str(sep);
        }
        out.push(*c as char);
    }
    digits(&out)
}

fn ru_plural(n: u64, one: &'static str, few: &'static str, many: &'static str) -> &'static str {
    let (m10, m100) = (n % 10, n % 100);
    if m10 == 1 && m100 != 11 {
        one
    } else if (2..=4).contains(&m10) && !(12..=14).contains(&m100) {
        few
    } else {
        many
    }
}

/// "12 items", "12 Objekte", "12 объектов" ...
pub fn items(n: u64) -> String {
    let c = int(n);
    match lang() {
        Lang::En => format!("{c} {}", if n == 1 { "item" } else { "items" }),
        Lang::De => format!("{c} {}", if n == 1 { "Objekt" } else { "Objekte" }),
        Lang::Ru => format!("{c} {}", ru_plural(n, "объект", "объекта", "объектов")),
        Lang::Zh => format!("{c} 项"),
        Lang::Hi => format!("{c} आइटम"),
        Lang::Ar => match n {
            1 => "عنصر واحد".into(),
            2 => "عنصران".into(),
            _ if (3..=10).contains(&(n % 100)) => format!("{c} عناصر"),
            _ => format!("{c} عنصر"),
        },
    }
}

/// "3 drives" ...
pub fn drives(n: u64) -> String {
    let c = int(n);
    match lang() {
        Lang::En => format!("{c} {}", if n == 1 { "drive" } else { "drives" }),
        Lang::De => format!("{c} {}", if n == 1 { "Laufwerk" } else { "Laufwerke" }),
        Lang::Ru => format!("{c} {}", ru_plural(n, "диск", "диска", "дисков")),
        Lang::Zh => format!("{c} 个驱动器"),
        Lang::Hi => format!("{c} ड्राइव"),
        Lang::Ar => format!("محركات الأقراص: {c}"),
    }
}

/// macOS style sizes: decimal units, locale decimal separator and unit names.
pub fn size(b: u64) -> String {
    let l = lang();
    if b < 1000 {
        let n = int(b);
        return match l {
            Lang::En => format!("{n} {}", if b == 1 { "byte" } else { "bytes" }),
            Lang::De => format!("{n} Byte"),
            Lang::Ru => format!("{n} {}", ru_plural(b, "байт", "байта", "байт")),
            Lang::Zh => format!("{n} 字节"),
            Lang::Hi => format!("{n} बाइट"),
            Lang::Ar => format!("{n} بايت"),
        };
    }
    let units: [&str; 5] = match l {
        Lang::Ru => ["КБ", "МБ", "ГБ", "ТБ", "ПБ"],
        Lang::Ar => ["كيلوبايت", "ميغابايت", "غيغابايت", "تيرابايت", "بيتابايت"],
        _ => ["KB", "MB", "GB", "TB", "PB"],
    };
    let mut v = b as f64 / 1000.0;
    let mut i = 0;
    while v >= 1000.0 && i < units.len() - 1 {
        v /= 1000.0;
        i += 1;
    }
    let s = if v < 10.0 { format!("{v:.1}") } else { format!("{v:.0}") };
    let s = match l {
        Lang::De | Lang::Ru => s.replace('.', ","),
        Lang::Ar => arabic_digits(&s.replace('.', "\u{066B}")),
        _ => s,
    };
    format!("{s} {}", units[i])
}

// ---- Dates ---------------------------------------------------------------------------

const MONTHS_EN: [&str; 12] = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];

/// Time of day in the locale's style.
pub fn time(h: u16, m: u16) -> String {
    let h12 = |h: u16| if h % 12 == 0 { 12 } else { h % 12 };
    match lang() {
        Lang::En => format!("{}:{m:02} {}", h12(h), if h < 12 { "AM" } else { "PM" }),
        Lang::Hi => format!("{}:{m:02} {}", h12(h), if h < 12 { "am" } else { "pm" }),
        Lang::Ar => arabic_digits(&format!("{}:{m:02} {}", h12(h), if h < 12 { "ص" } else { "م" })),
        _ => format!("{h:02}:{m:02}"),
    }
}

/// Full date (Gregorian) with time.
pub fn date_time(y: u16, mo: u16, d: u16, h: u16, mi: u16) -> String {
    let t = time(h, mi);
    match lang() {
        Lang::En => format!("{} {d}, {y} at {t}", MONTHS_EN[(mo.clamp(1, 12) - 1) as usize]),
        Lang::De | Lang::Ru => format!("{d:02}.{mo:02}.{y}, {t}"),
        Lang::Zh => format!("{y}年{mo}月{d}日 {t}"),
        Lang::Hi => format!("{d}/{mo}/{y}, {t}"),
        Lang::Ar => format!("{}\u{200F}/{}\u{200F}/{}، {t}", arabic_digits(&d.to_string()), arabic_digits(&mo.to_string()), arabic_digits(&y.to_string())),
    }
}

/// "Today at 6:37 PM", "Heute, 18:37", "今天 18:37" ...
pub fn relative_day(today: bool, h: u16, mi: u16) -> String {
    let day = tr(if today { T::Today } else { T::Yesterday });
    let t = time(h, mi);
    match lang() {
        Lang::En => format!("{day} at {t}"),
        Lang::Zh => format!("{day} {t}"),
        Lang::Ar => format!("{day}، {t}"),
        _ => format!("{day}, {t}"),
    }
}

/// Does the first strong character of the text read right to left (Arabic, Hebrew ...)?
pub fn is_rtl_text(s: &str) -> bool {
    for c in s.chars() {
        let u = c as u32;
        if (0x0590..=0x08FF).contains(&u) || (0xFB1D..=0xFDFF).contains(&u) || (0xFE70..=0xFEFF).contains(&u) {
            return true;
        }
        if c.is_alphabetic() {
            return false;
        }
    }
    false
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;

    // the language is process-wide: tests that switch it run one at a time
    static L: Mutex<()> = Mutex::new(());

    fn with<R>(l: Lang, f: impl FnOnce() -> R) -> R {
        let _g = L.lock().unwrap_or_else(|e| e.into_inner());
        set_lang(l);
        let r = f();
        set_lang(Lang::En);
        r
    }

    #[test]
    fn sizes_per_locale() {
        assert_eq!(with(Lang::En, || size(1)), "1 byte");
        assert_eq!(with(Lang::En, || size(5_600)), "5.6 KB");
        assert_eq!(with(Lang::De, || size(5_600)), "5,6 KB");
        assert_eq!(with(Lang::Ru, || size(2_300_000)), "2,3 МБ");
        assert_eq!(with(Lang::Ru, || size(3)), "3 байта");
        assert_eq!(with(Lang::Zh, || size(12)), "12 字节");
        assert_eq!(with(Lang::Ar, || size(5_600)), "٥٫٦ كيلوبايت");
    }

    #[test]
    fn plurals() {
        assert_eq!(with(Lang::En, || items(1)), "1 item");
        assert_eq!(with(Lang::Ru, || items(1)), "1 объект");
        assert_eq!(with(Lang::Ru, || items(3)), "3 объекта");
        assert_eq!(with(Lang::Ru, || items(11)), "11 объектов");
        assert_eq!(with(Lang::Ru, || items(22)), "22 объекта");
        assert_eq!(with(Lang::Ar, || items(2)), "عنصران");
        assert_eq!(with(Lang::Ar, || items(5)), "٥ عناصر");
        assert_eq!(with(Lang::De, || items(1234)), "1.234 Objekte");
        assert_eq!(with(Lang::Hi, || int(1234567)), "12,34,567");
    }

    #[test]
    fn dates() {
        assert_eq!(with(Lang::En, || date_time(2026, 12, 5, 18, 7)), "Dec 5, 2026 at 6:07 PM");
        assert_eq!(with(Lang::De, || date_time(2026, 12, 5, 18, 7)), "05.12.2026, 18:07");
        assert_eq!(with(Lang::Zh, || date_time(2026, 12, 5, 9, 7)), "2026年12月5日 09:07");
        assert_eq!(with(Lang::En, || relative_day(true, 0, 5)), "Today at 12:05 AM");
        assert_eq!(with(Lang::Ru, || relative_day(false, 9, 5)), "Вчера, 09:05");
        assert!(with(Lang::Ar, || time(13, 5)).contains('م'));
    }

    #[test]
    fn every_string_exists_in_every_language() {
        for t in [T::Favorites, T::QuickLook, T::Summarize, T::AiNoModel, T::PreviewCut, T::Yesterday] {
            for l in [Lang::En, Lang::De, Lang::Ru, Lang::Zh, Lang::Hi, Lang::Ar] {
                assert!(!with(l, || tr(t)).is_empty());
            }
        }
        assert_eq!(with(Lang::De, || key("Ctrl+Shift+N")), "Strg+Umschalt+N");
    }

    #[test]
    fn rtl_detection() {
        assert!(is_rtl_text("مجلد جديد"));
        assert!(is_rtl_text("123 ملف"));
        assert!(!is_rtl_text("file ملف"));
        assert!(!is_rtl_text("Ordner"));
    }
}
