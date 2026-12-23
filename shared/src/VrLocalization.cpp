#include <hksr_vr/VrLocalization.hpp>

#include <Windows.h>
#include <array>
#include <string>

namespace hksr::vr {
namespace {

constexpr std::size_t kConcreteLangCount = 13u; // ZhCn(0) .. Vi(12)

std::string NormalizeTag(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c >= 'A' && c <= 'Z')
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == '_')
            out.push_back('-');
        else
            out.push_back(c);
    }
    return out;
}

constexpr const char* kIniCodes[static_cast<std::size_t>(UiLanguage::Count)] = {
    "auto", "zh-CN", "zh-TW", "en", "ja", "ko", "de", "es", "fr", "id", "pt", "ru", "th", "vi",
};

constexpr const wchar_t* kNativeNames[static_cast<std::size_t>(UiLanguage::Count)] = {
    L"Auto",
    L"简体中文",
    L"繁體中文",
    L"English",
    L"日本語",
    L"한국어",
    L"Deutsch",
    L"Español",
    L"Français",
    L"Indonesia",
    L"Português",
    L"Русский",
    L"ไทย",
    L"Tiếng Việt",
};

struct LangRow {
    const wchar_t* v[kConcreteLangCount]; // [ZhCn, ZhTw, En, Ja, Ko, De, Es, Fr, Id, Pt, Ru, Th, Vi]
};

// clang-format off
constexpr LangRow kStrings[static_cast<std::size_t>(UiStr::Count)] = {
    // AppTitle
    {{L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR"}},
    // TabCamera
    {{L"视角与第一人称", L"視角與第一人稱", L"Camera & 1P", L"カメラ / 1人称", L"카메라 / 1인칭", L"Kamera & 1P", L"Cámara y 1P", L"Caméra & 1P", L"Kamera & 1P", L"Câmera e 1P", L"Камера и 1P", L"มุมกล้อง & 1P", L"Camera & 1P"}},
    // TabDisplay
    {{L"画面与比例", L"畫面與比例", L"Display & Scale", L"画質 / スケール", L"화면 / 비율", L"Bild & Maßstab", L"Imagen y escala", L"Affichage", L"Tampilan & Skala", L"Tela e escala", L"Экран и масштаб", L"ภาพและสัดส่วน", L"Hiển thị & Tỷ lệ"}},
    // TabControls
    {{L"操控与手柄", L"操控與手把", L"Controls", L"操作 / コントローラー", L"조작 / 컨트롤러", L"Steuerung", L"Controles", L"Contrôles", L"Kontrol", L"Controles", L"Управление", L"การควบคุม", L"Điều khiển"}},
    // TabSystem
    {{L"系统与语言", L"系統與語言", L"System & Language", L"システム / 言語", L"시스템 / 언어", L"System & Sprache", L"Sistema e idioma", L"Système & Langue", L"Sistem & Bahasa", L"Sistema e idioma", L"Система и язык", L"ระบบและภาษา", L"Hệ thống & Ngôn ngữ"}},

    // StatusConnected
    {{L"游戏已连接", L"遊戲已連線", L"Game Connected", L"ゲーム接続中", L"게임 연결됨", L"Spiel verbunden", L"Juego conectado", L"Jeu connecté", L"Game Terhubung", L"Jogo conectado", L"Игра подключена", L"เชื่อมต่อเกมแล้ว", L"Đã kết nối game"}},
    // StatusStandby
    {{L"等待游戏", L"等待遊戲", L"Waiting Game", L"ゲーム待機中", L"게임 대기 중", L"Warte auf Spiel", L"Esperando juego", L"En attente du jeu", L"Menunggu Game", L"Aguardando jogo", L"Ожидание игры", L"รอเชื่อมต่อเกม", L"Đang chờ game"}},
    // StatusFpActive
    {{L"大世界 1P 生效中", L"大世界 1P 生效中", L"Overworld 1P Live", L"探索1人称 有効", L"필드 1인칭 활성", L"1P-Erkundung aktiv", L"1P mundo activo", L"1P exploration actif", L"1P Dunia Aktif", L"1P exploração ativo", L"1P в мире активен", L"1P สำรวจทำงาน", L"1P thế giới đang bật"}},
    // StatusFpStandby
    {{L"大世界 1P 待机", L"大世界 1P 待命", L"Overworld 1P Standby", L"探索1人称 待機中", L"필드 1인칭 대기", L"1P-Erkundung bereit", L"1P mundo en espera", L"1P en veille", L"1P Dunia Siaga", L"1P em espera", L"1P в ожидании", L"1P สแตนด์บาย", L"1P đang chờ"}},
    // StatusScaleLabel
    {{L"比例", L"比例", L"Scale", L"縮尺", L"비율", L"Skala", L"Escala", L"Échelle", L"Skala", L"Escala", L"Масштаб", L"สัดส่วน", L"Tỷ lệ"}},
    // StatusCharDetected
    {{L"已识别角色身高", L"已識別角色身高", L"Character Height Ready", L"キャラ身長取得済", L"캐릭터 신장 감지됨", L"Figurgröße erkannt", L"Altura detectada", L"Taille détectée", L"Tinggi karakter siap", L"Altura detectada", L"Рост определён", L"ตรวจพบความสูงแล้ว", L"Đã đo chiều cao"}},
    // StatusCharPending
    {{L"进入大世界后自动读取身高", L"進入大世界後自動讀取身高", L"Enter world to read height", L"探索画面で身長を取得", L"월드 진입 시 신장 감지", L"Welt betreten für Größe", L"Entra al mundo para medir", L"Entrez en jeu pour mesurer", L"Masuk dunia untuk ukur", L"Entre no mundo p/ medir", L"Войдите в мир для замера", L"เข้าสู่โลกเพื่อวัดส่วนสูง", L"Vào thế giới để đo"}},

    // SecGeneralCamera
    {{L"常规视角模式", L"常規視角模式", L"General Camera Mode", L"通常カメラモード", L"일반 카메라 모드", L"Standard-Kameramodus", L"Modo de cámara general", L"Mode caméra général", L"Mode Kamera Umum", L"Modo de câmera geral", L"Обычный режим камеры", L"โหมดมุมกล้องทั่วไป", L"Chế độ camera chung"}},
    // DescGeneralCamera
    {{L"用于战斗、剧情、菜单，以及关闭第一人称时的大世界", L"用於戰鬥、劇情、選單，以及關閉第一人稱時的大世界", L"Used in battle, cutscenes, menus, and overworld when 1P is off", L"戦闘・ムービー・メニューおよび1人称オフ時の探索に適用", L"전투, 컷신, 메뉴 및 1인칭 해제 시 필드에 적용", L"Für Kampf, Szenen, Menüs und Erkundung ohne 1P", L"Para combate, escenas, menús y mundo sin 1P", L"Pour combat, cinématiques, menus et monde sans 1P", L"Untuk pertarungan, adegan, menu & dunia saat 1P mati", L"Para combate, cenas, menus e mundo com 1P desligado", L"Для боя, катсцен, меню и мира без 1P", L"ใช้ในการต่อสู้ คัตซีน เมนู และสำรวจเมื่อปิด 1P", L"Dùng trong chiến đấu, cắt cảnh, menu và khi tắt 1P"}},
    // ModeFollow
    {{L"跟随镜头", L"跟隨鏡頭", L"Follow Camera", L"カメラ追従", L"카메라 추적", L"Kamera folgen", L"Seguir cámara", L"Suivre caméra", L"Ikuti Kamera", L"Seguir câmera", L"Следовать", L"ตามมุมกล้อง", L"Theo camera"}},
    // ModeHorizon
    {{L"水平防晕", L"水平防暈", L"Horizon Lock", L"水平ロック", L"수평 고정", L"Horizont fix", L"Horizonte fijo", L"Horizon fixe", L"Kunci Horizon", L"Horizonte fixo", L"Горизонт", L"ล็อกแนวนอน", L"Khóa chân trời"}},
    // ModeFree
    {{L"自由定点", L"自由定點", L"Free Anchor", L"フリー固定", L"자유 고정", L"Freier Anker", L"Ancla libre", L"Ancrage libre", L"Jangkar Bebas", L"Âncora livre", L"Свободная", L"จุดอิสระ", L"Neo tự do"}},
    // BtnRecenter
    {{L"回正视角", L"回正視角", L"Recenter View", L"視点をリセット", L"시점 재정렬", L"Ansicht zentrieren", L"Recentrar vista", L"Recentrer la vue", L"Pusatkan Pandangan", L"Recentralizar visão", L"Центрировать вид", L"จัดมุมกล้องตรงกลาง", L"Căn giữa góc nhìn"}},
    // BtnResetOffset
    {{L"重置位移与朝向", L"重置位移與朝向", L"Reset Camera Offset", L"カメラ移動を初期化", L"카메라 오프셋 초기화", L"Offset zurücksetzen", L"Restablecer posición", L"Réinit. décalage", L"Reset Posisi Kamera", L"Redefinir deslocamento", L"Сброс смещения", L"รีเซ็ตตำแหน่งกล้อง", L"Đặt lại vị trí"}},

    // SecOverworldFp
    {{L"大世界第一人称", L"大世界第一人稱", L"Overworld First-Person", L"探索ファーストパーソン (1P)", L"필드 1인칭 시점", L"Erkundung Ego-Perspektive", L"Primera persona en mundo", L"Première personne (Monde)", L"Orang Pertama (Dunia)", L"Primeira pessoa no mundo", L"От первого лица в мире", L"มุมมองบุคคลที่ 1 (สำรวจ)", L"Góc nhìn thứ nhất"}},
    // DescOverworldFp
    {{L"探索大世界时自动切换第一人称；战斗、剧情和菜单自动回退常规视角", L"探索大世界時自動切換第一人稱；戰鬥、劇情和選單自動退回常規視角", L"Auto-activates during exploration; falls back smoothly in battle & cutscenes", L"探索中のみ自動有効化。戦闘・ムービー・メニューでは通常カメラへ自動切替", L"필드 탐색 시 자동 활성화되며 전투·컷신·메뉴에서는 일반 시점으로 자동 전환", L"Aktiv bei Erkundung; wechselt in Kampf & Szenen automatisch zurück", L"Se activa al explorar y vuelve automáticamente en combate y escenas", L"Actif en exploration ; bascule automatiquement en combat et cinématiques", L"Aktif otomatis saat eksplorasi; kembali ke kamera umum saat bertarung", L"Ativa ao explorar e volta automaticamente em batalhas e cenas", L"Авто-включение в мире; плавный возврат в бою и катсценах", L"เปิดอัตโนมัติขณะสำรวจ และสลับกลับอัตโนมัติในการต่อสู้และคัตซีน", L"Tự bật khi khám phá; tự chuyển về góc nhìn chung khi chiến đấu"}},
    // LblFpStyle
    {{L"追踪方式", L"追蹤方式", L"Tracking Style", L"トラッキング方式", L"추적 방식", L"Tracking-Modus", L"Seguimiento", L"Suivi", L"Gaya Pelacakan", L"Estilo de rastreio", L"Отслеживание", L"รูปแบบการติดตาม", L"Kiểu theo dõi"}},
    // FpStyleHeadDriven
    {{L"驱动角色头部", L"驅動角色頭部", L"Head-Driven", L"頭部連動", L"머리 연동", L"Kopfgesteuert", L"Dirigido por cabeza", L"Piloté par tête", L"Ikuti Kepala", L"Guiado pela cabeça", L"По голове", L"ขับเคลื่อนศีรษะ", L"Theo đầu"}},
    // FpStyleFollowAnim
    {{L"跟随动作 6DOF", L"跟隨動作 6DOF", L"Follow Anim", L"モーション追従", L"모션 추적", L"Anim. folgen", L"Seguir anim.", L"Suivre anim.", L"Ikuti Animasi", L"Seguir anim.", L"По анимации", L"ตามอนิเมชัน", L"Theo chuyển động"}},
    // FpStyleFixedHeight
    {{L"稳定眼高", L"穩定眼高", L"Steady Height", L"高さ固定", L"높이 고정", L"Feste Höhe", L"Altura fija", L"Hauteur fixe", L"Tinggi Tetap", L"Altura fixa", L"Фикс. высота", L"ความสูงคงที่", L"Độ cao cố định"}},
    // LblFpHeadHide
    {{L"头部遮挡处理", L"頭部遮擋處理", L"Head Visibility", L"頭部表示", L"머리 표시", L"Kopf-Sichtbarkeit", L"Visibilidad cabeza", L"Visibilité tête", L"Tampilan Kepala", L"Visibilidade cabeça", L"Видимость головы", L"การซ่อนศีรษะ", L"Hiển thị đầu"}},
    // FpHideAuto
    {{L"智能防遮挡", L"智慧防遮擋", L"Smart Auto", L"自動", L"자동", L"Auto", L"Automático", L"Auto", L"Otomatis", L"Automático", L"Авто", L"อัตโนมัติ", L"Tự động"}},
    // FpHideFace
    {{L"仅隐面部", L"僅隱面部", L"Hide Face", L"顔のみ非表示", L"얼굴만 숨김", L"Gesicht aus", L"Ocultar cara", L"Masquer visage", L"Sembunyi Wajah", L"Ocultar rosto", L"Скрыть лицо", L"ซ่อนใบหน้า", L"Ẩn khuôn mặt"}},
    // FpHideHead
    {{L"隐藏整头", L"隱藏整頭", L"Hide Head", L"頭部非表示", L"머리 숨김", L"Kopf aus", L"Ocultar cabeza", L"Masquer tête", L"Sembunyi Kepala", L"Ocultar cabeça", L"Скрыть голову", L"ซ่อนศีรษะ", L"Ẩn cả đầu"}},
    // LblFpEyeFwd
    {{L"眼位前后微调", L"眼位前後微調", L"Eye Forward Offset", L"視点 前後位置", L"시점 전후 오프셋", L"Augen-Vorwärts", L"Avance ocular", L"Décalage avant", L"Geser Mata Maju", L"Avanço ocular", L"Сдвиг глаз вперёд", L"ระยะสายตาหน้า-หลัง", L"Dịch mắt trước/sau"}},
    // LblFpEyeUp
    {{L"眼位高低微调", L"眼位高低微調", L"Eye Height Offset", L"視点 上下位置", L"시점 상하 오프셋", L"Augen-Höhe", L"Altura ocular", L"Décalage hauteur", L"Geser Mata Atas", L"Altura ocular", L"Высота глаз", L"ระดับสายตาสูง-ต่ำ", L"Dịch độ cao mắt"}},

    // SecRenderRes
    {{L"渲染清晰度", L"渲染清晰度", L"Render Resolution", L"レンダー解像度", L"렌더링 해상도", L"Render-Auflösung", L"Resolución de render", L"Résolution de rendu", L"Resolusi Render", L"Resolução de render", L"Разрешение рендера", L"ความละเอียดการเรนเดอร์", L"Độ phân giải kết xuất"}},
    // DescRenderRes
    {{L"基于头显推荐分辨率缩放，调高更清晰、调低更流畅", L"基於頭顯推薦解析度縮放，調高更清晰、調低更流暢", L"Scales per-eye resolution relative to headset default", L"ヘッドセット推奨解像度に対する倍率（高いほど高精細）", L"헤드셋 권장 해상도 대비 배율 (높을수록 선명함)", L"Skaliert die Auflösung pro Auge relativ zum Headset-Standard", L"Escala la resolución por ojo respecto al estándar del visor", L"Ajuste la résolution par œil selon le casque", L"Skala resolusi per mata dari standar headset", L"Escala a resolução por olho em relação ao padrão", L"Масштаб разрешения на глаз от стандарта шлема", L"ปรับขนาดความละเอียดต่อตาจากค่ามาตรฐานแว่น VR", L"Tỷ lệ độ phân giải mỗi mắt so với mặc định kính"}},
    // SecWorldScale
    {{L"世界比例与身高匹配", L"世界比例與身高匹配", L"World Scale & Height", L"ワールド縮尺 / 身長合わせ", L"월드 비율 및 신장 맞춤", L"Weltmaßstab & Größe", L"Escala del mundo", L"Échelle du monde", L"Skala Dunia & Tinggi", L"Escala do mundo", L"Масштаб мира и рост", L"สัดส่วนโลกและความสูง", L"Tỷ lệ thế giới & Chiều cao"}},
    // DescWorldScale
    {{L"数值越大世界越宏大，可按真实身高自动匹配角色比例", L"數值越大世界越宏大，可按真實身高自動匹配角色比例", L"Higher makes the world larger; match your real height to the character", L"数値が大きいほど世界が大きく見えます。実身長に合わせることも可能", L"값이 클수록 세계가 커 보이며, 실제 키에 맞춰 자동 보정할 수 있습니다", L"Größer = gewaltigere Welt; passt Maßstab an echte Körpergröße an", L"Mayor valor = mundo más grande; ajusta la escala a tu estatura", L"Plus élevé = monde plus grand ; adaptez à votre taille réelle", L"Lebih besar = dunia makin luas; sesuaikan dengan tinggi badan Anda", L"Maior = mundo maior; combine com sua altura real", L"Больше значение — крупнее мир; можно подогнать под ваш рост", L"ค่ายิ่งมากโลกยิ่งใหญ่ สามารถปรับให้ตรงกับส่วนสูงจริงได้", L"Số càng lớn thế giới càng rộng; có thể khớp theo chiều cao thật"}},
    // BtnMatchCharHeight
    {{L"一键匹配当前角色身高", L"一鍵匹配當前角色身高", L"Match Character Height", L"現在のキャラ身長に合わせる", L"현재 캐릭터 신장에 맞춤", L"An Figurgröße anpassen", L"Igualar altura actual", L"Adapter à la taille", L"Cocokkan Tinggi Karakter", L"Igualar altura atual", L"Подогнать под рост", L"ปรับให้ตรงส่วนสูงตัวละคร", L"Khớp chiều cao nhân vật"}},
    // LblAutoFitChar
    {{L"随切换角色自动适配比例", L"隨切換角色自動適配比例", L"Auto-Fit Per Character", L"キャラ切替時に自動調整", L"캐릭터 교체 시 자동 비율", L"Automatisch je Figur", L"Autoajustar por personaje", L"Auto-ajuster par perso", L"Otomatis Sesuai Karakter", L"Autoajustar por personagem", L"Авто-масштаб по герою", L"ปรับอัตโนมัติตามตัวละคร", L"Tự khớp theo nhân vật"}},
    // LblManualScale
    {{L"手动世界比例", L"手動世界比例", L"World Scale", L"ワールド縮尺", L"월드 비율", L"Weltmaßstab", L"Escala del mundo", L"Échelle du monde", L"Skala Dunia", L"Escala do mundo", L"Масштаб мира", L"สัดส่วนโลก", L"Tỷ lệ thế giới"}},
    // SecClarity
    {{L"画面稳定与近距离细节", L"畫面穩定與近距離細節", L"Visual Clarity & Comfort", L"画質安定・近距離表示", L"화면 안정화 및 근거리", L"Bildschärfe & Komfort", L"Claridad y confort", L"Netteté & Confort", L"Kejelasan & Kenyamanan", L"Nitidez e conforto", L"Чёткость и комфорт", L"ความคมชัดและความสบายตา", L"Độ nét & Thoải mái"}},
    // LblStereoAa
    {{L"抗锯齿策略", L"抗鋸齒策略", L"Stereo Anti-Aliasing", L"アンチエイリアス方式", L"안티앨리어싱 방식", L"Stereo-Kantenglättung", L"Antialiasing estéreo", L"Anticrénelage stéréo", L"Anti-Aliasing Stereo", L"Antialiasing estéreo", L"Стерео-сглаживание", L"ลบรอยหยักแบบสเตอริโอ", L"Khử răng cưa 3D"}},
    // AaDualEyeTaa
    {{L"双目独立 TAA", L"雙目獨立 TAA", L"Dual-Eye TAA", L"両目独立 TAA", L"양안 독립 TAA", L"Dual-Auge TAA", L"TAA doble ojo", L"TAA bi-oculaire", L"TAA Dua Mata", L"TAA olho duplo", L"TAA на оба глаза", L"TAA แยกสองตา", L"TAA hai mắt"}},
    // AaCleanFxaa
    {{L"纯净 FXAA (零拖影)", L"純淨 FXAA (零拖影)", L"Clean FXAA", L"クリーン FXAA", L"클린 FXAA", L"Klares FXAA", L"FXAA limpio", L"FXAA net", L"FXAA Bersih", L"FXAA limpo", L"Чистый FXAA", L"FXAA ไร้ภาพซ้อน", L"FXAA sạch"}},
    // LblCloseFade
    {{L"防止近距离模型透明虚化", L"防止近距離模型透明虛化", L"Keep Close-Up Models Solid", L"近距離ディザー透過を無効化", L"근거리 모델 반투명 방지", L"Nah-Ausblendung aus", L"Evitar desvanecido cercano", L"Éviter transparence proche", L"Cegah Model Transparan Dekat", L"Evitar transparência próxima", L"Без прозрачности вблизи", L"ปิดการจางเมื่อเข้าใกล้", L"Chống mờ khi lại gần"}},
    // DescCloseFade
    {{L"凑近观看角色时保持清晰不半透明", L"湊近觀看角色時保持清晰不半透明", L"Prevents characters from turning dotted/transparent up close", L"キャラに近づいた時の網掛け透過を防ぎます", L"캐릭터에 가까이 다가가도 반투명해지지 않게 유지", L"Verhindert das Ausblenden von Figuren aus nächster Nähe", L"Evita que los personajes se vuelvan transparentes de cerca", L"Empêche les personnages de devenir transparents de près", L"Mencegah karakter menjadi transparan saat dilihat dekat", L"Evita que personagens fiquem transparentes de perto", L"Персонажи не становятся прозрачными при приближении", L"ป้องกันตัวละครจางลงเมื่อมองระยะใกล้", L"Giữ nhân vật rõ nét khi nhìn gần"}},
    // LblContactShadow
    {{L"关闭角色接触阴影 (排障)", L"關閉角色接觸陰影 (排障)", L"Disable Capsule Shadow", L"カプセル陰影を無効化", L"캡슐 그림자 끄기", L"Kapsel-Schatten aus", L"Desactivar sombra cápsula", L"Désactiver ombre capsule", L"Matikan Bayangan Kapsul", L"Desativar sombra cápsula", L"Откл. капсульную тень", L"ปิดเงาแคปซูล", L"Tắt bóng tiếp xúc"}},
    // DescContactShadow
    {{L"仅在角色脚底阴影异常时开启", L"僅在角色腳底陰影異常時開啟", L"Only enable if character contact shadows look glitchy", L"足元の接触影が乱れる場合のみオンにしてください", L"발밑 그림자에 이상이 보일 때만 켜세요", L"Nur aktivieren, wenn Bodenschatten fehlerhaft aussehen", L"Activar solo si las sombras de contacto fallan", L"Activer seulement si les ombres au sol buggent", L"Aktifkan hanya jika bayangan karakter bermasalah", L"Ative apenas se sombras de contato falharem", L"Включайте только при артефактах теней", L"เปิดใช้เฉพาะเมื่อเงาใต้ตัวละครผิดปกติ", L"Chỉ bật khi bóng dưới chân bị lỗi"}},
    // LblNearCutoff
    {{L"最近可视距离", L"最近可視距離", L"Near View Distance", L"近距離クリップ距離", L"근거리 시야 한계", L"Nahsicht-Grenze", L"Distancia mínima visible", L"Distance min. visible", L"Jarak Pandang Terdekat", L"Distância mínima visível", L"Мин. дистанция обзора", L"ระยะการมองเห็นใกล้สุด", L"Khoảng nhìn gần nhất"}},
    // DescNearCutoff
    {{L"越近贴脸越不易被裁切，过小可能引起远景闪烁", L"越近貼臉越不易被裁切，過小可能引起遠景閃爍", L"Smaller lets you lean closer; too small may cause distant flicker", L"小さいほど近づけますが、小さすぎると遠景がちらつく場合があります", L"작을수록 가까이 볼 수 있으나 너무 작으면 원경이 깜빡일 수 있음", L"Kleiner = näher herangehen; zu klein kann Fernflimmern erzeugen", L"Menor permite acercarte más; muy bajo puede parpadear a lo lejos", L"Plus petit = plus proche ; trop petit peut faire scintiller le fond", L"Makin kecil bisa makin dekat; terlalu kecil bisa berkedip jauh", L"Menor permite chegar mais perto; muito baixo pode piscar ao longe", L"Меньше — ближе обзор; слишком мало может давать мерцание", L"ค่าน้อยมองใกล้ได้มากขึ้น แต่ต่ำเกินไปฉากไกลอาจกะพริบ", L"Nhỏ hơn để nhìn gần hơn; quá nhỏ có thể nháy cảnh xa"}},

    // SecGamepadLayout
    {{L"虚拟手柄十字键方案", L"虛擬手把十字鍵方案", L"Gamepad D-Pad Mapping", L"仮想パッド 十字キー方式", L"가상 패드 십자키 방식", L"Gamepad Steuerkreuz", L"Cruceta del mando", L"Croix directionnelle", L"Tata Letak D-Pad", L"Mapeamento D-Pad", L"Раскладка крестовины", L"รูปแบบปุ่มทิศทางจอย", L"Bố cục D-Pad tay cầm"}},
    // DescGamepadLayout
    {{L"在游戏面板开启时生效，可按习惯选择触发十字键的方式", L"在遊戲面板開啟時生效，可按習慣選擇觸發十字鍵的方式", L"Controls how Xbox D-Pad directions are triggered in Game Panel mode", L"ゲームパネル表示中にXbox十字キーを入力する方法を選択します", L"게임 패널 모드에서 Xbox 십자키를 입력하는 방식 선택", L"Steuert, wie das Xbox-Steuerkreuz im Spielmodus ausgelöst wird", L"Define cómo activar la cruceta Xbox en el modo panel", L"Définit comment déclencher la croix Xbox en mode jeu", L"Cara memicu tombol D-Pad Xbox saat panel game aktif", L"Define como acionar o D-Pad Xbox no modo jogo", L"Способ нажатия крестовины Xbox в игровом режиме", L"กำหนดวิธีกดปุ่มทิศทาง Xbox ในโหมดแผงเกม", L"Chọn cách kích hoạt D-Pad Xbox khi mở bảng game"}},
    // GpThumbTilt
    {{L"拇指托倾斜", L"拇指托傾斜", L"Thumb Tilt", L"サムレスト傾け", L"엄지 터치 기울임", L"Daumen-Neigung", L"Inclinación pulgar", L"Inclinaison pouce", L"Miring Ibu Jari", L"Inclinar polegar", L"Наклон кисти", L"เอียงข้อมือ", L"Nghiêng ngón cái"}},
    // GpLeftGrip
    {{L"左抓握 + 摇杆", L"左抓握 + 搖桿", L"Left Grip", L"左グリップ+スティック", L"왼손 그립+스틱", L"Linker Griff", L"Agarre izq.", L"Grip gauche", L"Grip Kiri", L"Gatilho esq.", L"Левый хват", L"กริปซ้าย", L"Cầm trái"}},
    // GpMenuStick
    {{L"菜单键 + 摇杆", L"選單鍵 + 搖桿", L"Menu + Stick", L"メニュー+スティック", L"메뉴+스틱", L"Menü + Stick", L"Menú + Stick", L"Menu + Stick", L"Menu + Stik", L"Menu + Stick", L"Меню + стик", L"เมนู + ก้านโยก", L"Menu + Cần"}},
    // SecPointerClick
    {{L"游戏面板指针与防抖", L"遊戲面板指標與防抖", L"HUD Pointer & Click Stabilization", L"HUDポインター / ブレ補正", L"HUD 포인터 및 떨림 방지", L"HUD-Zeiger & Stabilisierung", L"Puntero HUD y estabilidad", L"Pointeur HUD & stabilité", L"Penunjuk HUD & Stabilizer", L"Ponteiro HUD e estabilização", L"Указатель HUD и антидрожь", L"เคอร์เซอร์ HUD และกันสั่น", L"Con trỏ HUD & Chống rung"}},
    // LblMouseAlwaysOn
    {{L"靠近面板直接启用鼠标", L"靠近面板直接啟用滑鼠", L"Always-On Near Pointer", L"近づくだけでマウス有効", L"패널 근접 시 바로 마우스", L"Zeiger immer aktiv", L"Puntero siempre activo", L"Pointeur toujours actif", L"Penunjuk Selalu Aktif", L"Ponteiro sempre ativo", L"Указатель всегда вкл.", L"เปิดเมาส์ทันทีเมื่อเข้าใกล้", L"Luôn bật chuột khi gần"}},
    // DescMouseAlwaysOn
    {{L"关闭时需轻触拇指托才激活鼠标，避免误触画面", L"關閉時需輕觸拇指托才啟用滑鼠，避免誤觸畫面", L"When off, lightly rest thumb on thumbrest to enable pointer", L"オフ時はサムレストに触れた時だけポインターを有効化", L"꺼두면 썸레스트에 엄지를 댔을 때만 포인터가 활성화됨", L"Wenn aus: Daumenablage berühren zum Aktivieren", L"Si está apagado, toca el reposapulgar para activar", L"Si désactivé, touchez le repose-pouce pour activer", L"Jika mati, sentuh sandaran jempol untuk mengaktifkan", L"Desligado: toque o apoio do polegar para ativar", L"Если выкл., коснитесь площадки под палец для курсора", L"เมื่อปิด ต้องแตะที่พักนิ้วโป้งเพื่อเปิดเมาส์", L"Khi tắt, chạm điểm tựa ngón cái để bật chuột"}},
    // LblClickDeadzone
    {{L"点击防误拖阈值", L"點擊防誤拖閾值", L"Click Anti-Drag Deadzone", L"クリック誤ドラッグ防止", L"클릭 오작동 방지 범위", L"Klick-Totzone", L"Zona muerta de clic", L"Zone morte de clic", L"Batas Anti-Geser Klik", L"Zona morta do clique", L"Анти-перетаскивание", L"ระยะกันลากพลาดเมื่อคลิก", L"Chống kéo nhầm khi bấm"}},
    // DescClickDeadzone
    {{L"按扳机点击时忽略手部微小抖动，0mm 为关闭", L"按扳機點擊時忽略手部微小抖動，0mm 為關閉", L"Ignores tiny hand tremor during trigger clicks (0 mm = off)", L"トリガー押下時の手ブレを吸収し誤ドラッグを防ぎます（0mmでオフ）", L"트리거 클릭 시 미세한 손떨림을 무시합니다 (0mm = 끄기)", L"Ignoriert leichtes Zittern beim Klicken (0 mm = aus)", L"Ignora pequeños temblores al hacer clic (0 mm = desactivado)", L"Ignore les micro-tremblements au clic (0 mm = désactivé)", L"Abaikan getaran tangan saat klik pelatuk (0 mm = mati)", L"Ignora tremores leves ao clicar (0 mm = desligado)", L"Игнорирует дрожание руки при клике (0 мм = выкл.)", L"ตัดการสั่นของมือขณะกดคลิก (0 มม. = ปิด)", L"Bỏ qua rung tay nhỏ khi bấm cò (0 mm = tắt)"}},
    // LblHaptics
    {{L"手柄触觉震动反馈", L"手把觸覺震動回饋", L"Controller Haptics", L"コントローラー振動", L"컨트롤러 진동 피드백", L"Controller-Vibration", L"Vibración háptica", L"Retour haptique", L"Getaran Kontroler", L"Vibração háptica", L"Виброотдача", L"การสั่นของคอนโทรลเลอร์", L"Rung phản hồi tay cầm"}},
    // SecViewControls
    {{L"无面板视角操控", L"無面板視角操控", L"View Mode Controls (No Panel)", L"視点操作モード（パネル非表示時）", L"시점 조작 모드 (패널 닫힘)", L"Ansichtssteuerung (Ohne Panel)", L"Control de vista (Sin panel)", L"Contrôle vue (Sans panneau)", L"Kontrol Pandangan (Tanpa Panel)", L"Controle de visão (Sem painel)", L"Режим обзора (без панели)", L"ควบคุมมุมมอง (เมื่อปิดแผง)", L"Điều khiển góc nhìn (Ẩn bảng)"}},
    // LblMoveSpeed
    {{L"移动速度档位", L"移動速度檔位", L"Move Speed", L"移動スピード", L"이동 속도", L"Tempo", L"Velocidad", L"Vitesse", L"Kecepatan", L"Velocidade", L"Скорость", L"ความเร็ว", L"Tốc độ"}},
    // SpeedSlow
    {{L"精细 0.5x", L"精細 0.5x", L"Slow 0.5x", L"微調整 0.5x", L"정밀 0.5x", L"Fein 0.5x", L"Lento 0.5x", L"Lent 0.5x", L"Halus 0.5x", L"Lento 0.5x", L"Точно 0.5x", L"ละเอียด 0.5x", L"Chậm 0.5x"}},
    // SpeedNormal
    {{L"标准 1.5x", L"標準 1.5x", L"Normal 1.5x", L"標準 1.5x", L"보통 1.5x", L"Normal 1.5x", L"Normal 1.5x", L"Normal 1.5x", L"Normal 1.5x", L"Normal 1.5x", L"Обычно 1.5x", L"ปกติ 1.5x", L"Vừa 1.5x"}},
    // SpeedFast
    {{L"快速 4.0x", L"快速 4.0x", L"Fast 4.0x", L"高速 4.0x", L"빠름 4.0x", L"Schnell 4.0x", L"Rápido 4.0x", L"Rapide 4.0x", L"Cepat 4.0x", L"Rápido 4.0x", L"Быстро 4.0x", L"เร็ว 4.0x", L"Nhanh 4.0x"}},
    // DescViewCheatSheet
    {{L"左摇杆移动 (按L3变速) · 右摇杆转向 (按R3复位) · 扳机升降 · 抓握拉动世界 · A/X切换视角 · B/Y开关1P",
      L"左搖桿移動 (按L3變速) · 右搖桿轉向 (按R3復位) · 扳機升降 · 抓握拉動世界 · A/X切換視角 · B/Y開關1P",
      L"LS Move (L3 Speed) · RS Turn (R3 Reset) · LT/RT Height · Grip Pull World · A/X Mode · B/Y 1P",
      L"左スティック移動(L3変速) · 右回転(R3戻す) · トリガー昇降 · グリップ世界移動 · A/X視点 · B/Y 1P",
      L"좌스틱 이동(L3 속도) · 우스틱 회전(R3 리셋) · 트리거 높이 · 그립 월드이동 · A/X 모드 · B/Y 1P",
      L"LS Bewegen (L3 Tempo) · RS Drehen (R3 Reset) · LT/RT Höhe · Griff Welt ziehen · A/X Modus · B/Y 1P",
      L"LS Mover (L3 Vel.) · RS Girar (R3 Reset) · LT/RT Altura · Agarre Mover mundo · A/X Modo · B/Y 1P",
      L"LS Dépl. (L3 Vit.) · RS Tourner (R3 Réinit.) · LT/RT Hauteur · Grip Tirer monde · A/X Mode · B/Y 1P",
      L"LS Gerak (L3 Kec.) · RS Putar (R3 Reset) · LT/RT Tinggi · Grip Tarik Dunia · A/X Mode · B/Y 1P",
      L"LS Mover (L3 Vel.) · RS Girar (R3 Reset) · LT/RT Altura · Grip Puxar mundo · A/X Modo · B/Y 1P",
      L"LS Движ. (L3 скор.) · RS Поворот (R3 сброс) · LT/RT Высота · Хват Мир · A/X Режим · B/Y 1P",
      L"ก้านซ้ายเดิน (L3 ความเร็ว) · ก้านขวาหัน (R3 รีเซ็ต) · ไกขึ้นลง · กริปลากโลก · A/X โหมด · B/Y 1P",
      L"LS Di chuyển (L3 tốc) · RS Xoay (R3 đặt lại) · LT/RT Cao · Grip Kéo thế giới · A/X Chế độ · B/Y 1P"}},

    // SecLanguage
    {{L"界面语言", L"介面語言", L"Interface Language", L"表示言語", L"인터페이스 언어", L"Oberflächensprache", L"Idioma de interfaz", L"Langue d'interface", L"Bahasa Antarmuka", L"Idioma da interface", L"Язык интерфейса", L"ภาษาของอินเทอร์เฟซ", L"Ngôn ngữ giao diện"}},
    // DescLanguage
    {{L"默认自动跟随崩坏：星穹铁道游戏语言，也可手动指定", L"預設自動跟隨崩壞：星穹鐵道遊戲語言，亦可手動指定", L"Automatically follows Honkai: Star Rail game language, or pick manually", L"ゲーム内の言語設定に自動追従します（手動指定も可能）", L"게임 언어 설정을 자동으로 따르며 직접 지정할 수도 있습니다", L"Folgt automatisch der Spielsprache oder manuell wählen", L"Sigue automáticamente el idioma del juego o elige uno manual", L"Suit automatiquement la langue du jeu ou choix manuel", L"Mengikuti bahasa game secara otomatis atau pilih manual", L"Segue automaticamente o idioma do jogo ou escolha manualmente", L"Автоматически следует за языком игры или выберите вручную", L"ปรับตามภาษาในเกมอัตโนมัติ หรือเลือกเองได้", L"Tự động theo ngôn ngữ trong game hoặc chọn thủ công"}},
    // LangAutoFollow
    {{L"跟随游戏语言 (自动)", L"跟隨遊戲語言 (自動)", L"Auto (Follow Game)", L"ゲーム言語に追従 (自動)", L"게임 언어 따라가기 (자동)", L"Automatisch (Spielsprache)", L"Auto (Seguir juego)", L"Auto (Langue du jeu)", L"Otomatis (Ikuti Game)", L"Auto (Seguir jogo)", L"Авто (язык игры)", L"อัตโนมัติ (ตามเกม)", L"Tự động (Theo game)"}},
    // SecPanelPref
    {{L"手持面板偏好", L"手持面板偏好", L"Handheld Panel Preference", L"パネル保持ハンド", L"패널 기본 손", L"Panel-Hand", L"Mano del panel", L"Main du panneau", L"Tangan Panel", L"Mão do painel", L"Рука для панели", L"มือที่ถือแผง", L"Tay cầm bảng"}},
    // LblPanelHand
    {{L"默认持有手", L"預設持有手", L"Default Holding Hand", L"デフォルト保持手", L"기본 패널 손", L"Standard-Hand", L"Mano predeterminada", L"Main par défaut", L"Tangan Default", L"Mão padrão", L"Основная рука", L"มือเริ่มต้น", L"Tay mặc định"}},
    // HandLeft
    {{L"左手", L"左手", L"Left Hand", L"左手", L"왼손", L"Links", L"Izquierda", L"Gauche", L"Kiri", L"Esquerda", L"Левая", L"ซ้าย", L"Tay trái"}},
    // HandRight
    {{L"右手", L"右手", L"Right Hand", L"右手", L"오른손", L"Rechts", L"Derecha", L"Droite", L"Kanan", L"Direita", L"Правая", L"ขวา", L"Tay phải"}},

    // StateOn
    {{L"开", L"開", L"ON", L"オン", L"켜짐", L"EIN", L"SÍ", L"OUI", L"ON", L"LIG", L"ВКЛ", L"เปิด", L"BẬT"}},
    // StateOff
    {{L"关", L"關", L"OFF", L"オフ", L"꺼짐", L"AUS", L"NO", L"NON", L"OFF", L"DES", L"ВЫКЛ", L"ปิด", L"TẮT"}},

    // RecenterTitle
    {{L"视角回正模式", L"視角回正模式", L"Recenter View", L"視点リセットモード", L"시점 재정렬 모드", L"Ansicht zentrieren", L"Recentrar vista", L"Recentrage de la vue", L"Mode Pusatkan Pandangan", L"Recentralizar visão", L"Центрирование вида", L"โหมดจัดมุมกล้อง", L"Căn giữa góc nhìn"}},
    // RecenterHint
    {{L"请面向正前方保持舒适姿势，按任意手柄按键确认回正", L"請面向正前方保持舒適姿勢，按任意手把按鍵確認回正", L"Look straight ahead comfortably, then press any controller button", L"正面を向いて楽な姿勢をとり、任意のコントローラーボタンを押してください", L"편안한 자세로 정면을 바라본 뒤 아무 컨트롤러 버튼이나 누르세요", L"Blicke bequem geradeaus und drücke eine beliebige Taste", L"Mira cómodamente al frente y pulsa cualquier botón del mando", L"Regardez droit devant et appuyez sur n'importe quel bouton", L"Hadap lurus dengan nyaman, lalu tekan tombol apa saja", L"Olhe confortavelmente para frente e aperte qualquer botão", L"Смотрите прямо и нажмите любую кнопку контроллера", L"มองตรงไปข้างหน้าอย่างสบาย แล้วกดปุ่มใดก็ได้เพื่อยืนยัน", L"Nhìn thẳng thoải mái rồi nhấn phím tay cầm bất kỳ để xác nhận"}},
    // RecenterReleaseHint
    {{L"请先松开当前按住的按键...", L"請先鬆開目前按住的按鍵...", L"Release held buttons first...", L"押しているボタンを離してください...", L"누르고 있는 버튼을 먼저 놓아주세요...", L"Gehaltene Tasten zuerst loslassen...", L"Suelta los botones primero...", L"Relâchez d'abord les boutons...", L"Lepaskan tombol terlebih dahulu...", L"Solte os botões primeiro...", L"Сначала отпустите кнопки...", L"กรุณาปล่อยปุ่มที่กดค้างไว้ก่อน...", L"Hãy thả các phím đang giữ trước..."}},

    // ToastRecentered
    {{L"视角已回正", L"視角已回正", L"View Recentered", L"視点をリセットしました", L"시점이 재정렬되었습니다", L"Ansicht zentriert", L"Vista recentrada", L"Vue recentrée", L"Pandangan Dipusatkan", L"Visão recentralizada", L"Вид центрирован", L"จัดมุมกล้องเรียบร้อย", L"Đã căn giữa góc nhìn"}},
    // ToastOffsetReset
    {{L"视角位移与朝向已恢复", L"視角位移與朝向已恢復", L"Camera Offset Reset", L"カメラ位置をリセットしました", L"카메라 오프셋 초기화됨", L"Kamera-Offset zurückgesetzt", L"Posición de cámara reiniciada", L"Décalage réinitialisé", L"Posisi Kamera Direset", L"Posição da câmera redefinida", L"Смещение камеры сброшено", L"รีเซ็ตตำแหน่งกล้องแล้ว", L"Đã đặt lại vị trí camera"}},
    // ToastModePrefix
    {{L"视角模式: ", L"視角模式: ", L"Camera: ", L"カメラ: ", L"카메라: ", L"Kamera: ", L"Cámara: ", L"Caméra : ", L"Kamera: ", L"Câmera: ", L"Камера: ", L"มุมกล้อง: ", L"Camera: "}},
    // ToastFpOn
    {{L"大世界第一人称: 开启", L"大世界第一人稱: 開啟", L"Overworld 1P: ON", L"探索1人称: オン", L"필드 1인칭: 켜짐", L"Erkundung 1P: EIN", L"1P mundo: ACTIVADO", L"1P monde : ACTIVÉ", L"1P Dunia: AKTIF", L"1P mundo: LIGADO", L"1P в мире: ВКЛ", L"มุมมอง 1P: เปิด", L"Góc nhìn 1P: BẬT"}},
    // ToastFpOff
    {{L"大世界第一人称: 关闭", L"大世界第一人稱: 關閉", L"Overworld 1P: OFF", L"探索1人称: オフ", L"필드 1인칭: 꺼짐", L"Erkundung 1P: AUS", L"1P mundo: DESACTIVADO", L"1P monde : DÉSACTIVÉ", L"1P Dunia: MATI", L"1P mundo: DESLIGADO", L"1P в мире: ВЫКЛ", L"มุมมอง 1P: ปิด", L"Góc nhìn 1P: TẮT"}},
    // ToastSpeedPrefix
    {{L"移动速度: ", L"移動速度: ", L"Move Speed: ", L"移動速度: ", L"이동 속도: ", L"Tempo: ", L"Velocidad: ", L"Vitesse : ", L"Kecepatan: ", L"Velocidade: ", L"Скорость: ", L"ความเร็ว: ", L"Tốc độ: "}},

    // WinTitle
    {{L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR", L"HKSR VR"}},
    // WinHintLine1
    {{L"头显就绪后自动进入 VR；所有参数可在头显内设置面板调节，自动保存至 hksr-vr-settings.ini。",
      L"頭顯就緒後自動進入 VR；所有參數可在頭顯內設定面板調節，自動儲存至 hksr-vr-settings.ini。",
      L"VR activates automatically when your headset is ready. Adjust settings in-VR (auto-saved to hksr-vr-settings.ini).",
      L"ヘッドセット準備完了で自動的にVR起動。設定はVR内パネルから調整でき、hksr-vr-settings.iniに自動保存されます。",
      L"헤드셋이 준비되면 VR이 자동 시작됩니다. 설정은 VR 패널에서 조절하며 hksr-vr-settings.ini에 자동 저장됩니다.",
      L"VR startet automatisch bei bereitem Headset. Einstellungen im VR-Menü (gespeichert in hksr-vr-settings.ini).",
      L"La RV se activa automáticamente al detectar el visor. Ajusta todo en RV (guardado en hksr-vr-settings.ini).",
      L"La VR s'active automatiquement dès que le casque est prêt. Réglez tout en VR (sauvé dans hksr-vr-settings.ini).",
      L"VR aktif otomatis saat headset siap. Atur semua di panel VR (otomatis disimpan ke hksr-vr-settings.ini).",
      L"O VR ativa automaticamente quando o headset estiver pronto. Ajuste no painel VR (salvo em hksr-vr-settings.ini).",
      L"VR запускается автоматически при готовности шлема. Настройки в VR-панели сохраняются в hksr-vr-settings.ini.",
      L"VR จะทำงานอัตโนมัติเมื่อแว่นพร้อม ปรับตั้งค่าได้ในแผง VR (บันทึกอัตโนมัติที่ hksr-vr-settings.ini)",
      L"VR tự kích hoạt khi kính sẵn sàng. Chỉnh cài đặt trong VR (tự lưu vào hksr-vr-settings.ini)."}},
    // WinHintLine2
    {{L"关闭此窗口即安全退出 VR 模式并恢复桌面显示。",
      L"關閉此視窗即安全退出 VR 模式並恢復桌面顯示。",
      L"Close this window to cleanly exit VR mode and restore normal desktop rendering.",
      L"このウィンドウを閉じるとVRを安全に終了し、通常表示に戻ります。",
      L"이 창을 닫으면 VR 모드를 안전하게 종료하고 일반 화면으로 복원합니다.",
      L"Schließe dieses Fenster, um VR sauber zu beenden.",
      L"Cierra esta ventana para salir de RV de forma segura.",
      L"Fermez cette fenêtre pour quitter la VR proprement.",
      L"Tutup jendela ini untuk keluar dari mode VR dengan aman.",
      L"Feche esta janela para sair do modo VR com segurança.",
      L"Закройте это окно для корректного выхода из VR.",
      L"ปิดหน้าต่างนี้เพื่อออกจากโหมด VR อย่างปลอดภัย",
      L"Đóng cửa sổ này để thoát chế độ VR an toàn."}},
    // WinBtnRecenter
    {{L"回正视角", L"回正視角", L"Recenter", L"視点リセット", L"시점 재정렬", L"Zentrieren", L"Recentrar", L"Recentrer", L"Pusatkan", L"Recentralizar", L"Центрировать", L"จัดมุมกล้อง", L"Căn giữa"}},
    // WinBtnReconnect
    {{L"重连 OpenXR", L"重連 OpenXR", L"Reconnect OpenXR", L"OpenXR 再接続", L"OpenXR 재연결", L"OpenXR neu verb.", L"Reconectar OpenXR", L"Reconnecter OpenXR", L"Hubungkan Ulang", L"Reconectar OpenXR", L"Переподкл. OpenXR", L"เชื่อมต่อใหม่", L"Kết nối lại"}},
    // WinBtnOpenIni
    {{L"打开配置文件", L"開啟設定檔", L"Open Settings INI", L"設定ファイルを開く", L"설정 파일 열기", L"INI öffnen", L"Abrir INI", L"Ouvrir INI", L"Buka File INI", L"Abrir INI", L"Открыть INI", L"เปิดไฟล์ตั้งค่า", L"Mở tệp INI"}},
    // WinLblOpenXr
    {{L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : ", L"OpenXR   : "}},
    // WinLblGame
    {{L"游戏状态 : ", L"遊戲狀態 : ", L"Game     : ", L"ゲーム   : ", L"게임 상태: ", L"Spiel    : ", L"Juego    : ", L"Jeu      : ", L"Game     : ", L"Jogo     : ", L"Игра     : ", L"เกม      : ", L"Game     : "}},
    // WinLblSwapchain
    {{L"画面输出 : ", L"畫面輸出 : ", L"Output   : ", L"出力     : ", L"화면 출력: ", L"Ausgabe  : ", L"Salida   : ", L"Sortie   : ", L"Output   : ", L"Saída    : ", L"Вывод    : ", L"เอาต์พุต : ", L"Đầu ra   : "}},
    // WinLblGamepad
    {{L"虚拟手柄 : ", L"虛擬手把 : ", L"Gamepad  : ", L"パッド   : ", L"가상 패드: ", L"Gamepad  : ", L"Mando    : ", L"Manette  : ", L"Gamepad  : ", L"Controle : ", L"Геймпад  : ", L"จอยจำลอง : ", L"Tay cầm  : "}},
    // WinLblConfig
    {{L"配置文件 : ", L"設定檔案 : ", L"Config   : ", L"設定パス : ", L"설정 파일: ", L"Konfig   : ", L"Config   : ", L"Config   : ", L"Konfig   : ", L"Config   : ", L"Конфиг   : ", L"ไฟล์ตั้งค่า: ", L"Cấu hình : "}},
    // WinGameConnected
    {{L"已连接", L"已連線", L"Connected", L"接続済み", L"연결됨", L"Verbunden", L"Conectado", L"Connecté", L"Terhubung", L"Conectado", L"Подключено", L"เชื่อมต่อแล้ว", L"Đã kết nối"}},
    // WinGameWaiting
    {{L"未连接 (等待 StarRail + Hksr.Vr.dll)", L"未連線 (等待 StarRail + Hksr.Vr.dll)", L"Disconnected (waiting for StarRail + Hksr.Vr.dll)", L"未接続 (StarRail + Hksr.Vr.dll 待機中)", L"미연결 (StarRail + Hksr.Vr.dll 대기 중)", L"Nicht verbunden (warte auf StarRail + Hksr.Vr.dll)", L"Desconectado (esperando StarRail + Hksr.Vr.dll)", L"Déconnecté (attente de StarRail + Hksr.Vr.dll)", L"Terputus (menunggu StarRail + Hksr.Vr.dll)", L"Desconectado (aguardando StarRail + Hksr.Vr.dll)", L"Не подключено (ожидание StarRail + Hksr.Vr.dll)", L"ไม่ได้เชื่อมต่อ (รอ StarRail + Hksr.Vr.dll)", L"Chưa kết nối (chờ StarRail + Hksr.Vr.dll)"}},
    // WinSwapStandby
    {{L"待机", L"待命", L"Standby", L"待機中", L"대기 중", L"Bereitschaft", L"En espera", L"En veille", L"Siaga", L"Em espera", L"Ожидание", L"สแตนด์บาย", L"Chờ"}},
    // WinFramesSubmitted
    {{L" | 已提交帧: ", L" | 已提交幀: ", L" | Frames: ", L" | 送信フレーム: ", L" | 제출 프레임: ", L" | Bilder: ", L" | Fotogramas: ", L" | Images : ", L" | Frame: ", L" | Quadros: ", L" | Кадров: ", L" | เฟรม: ", L" | Khung hình: "}},
    // WinGamepadInit
    {{L"初始化中...", L"初始化中...", L"Initializing...", L"初期化中...", L"초기화 중...", L"Initialisiere...", L"Inicializando...", L"Initialisation...", L"Menginisialisasi...", L"Inicializando...", L"Инициализация...", L"กำลังเริ่มต้น...", L"Đang khởi tạo..."}},
    // WinAlreadyRunning
    {{L"HKSR VR 或 HksrVrDevSim 已在运行中。\r\n请先关闭已有实例窗口后再启动。",
      L"HKSR VR 或 HksrVrDevSim 已在執行中。\r\n請先關閉現有視窗後再啟動。",
      L"HKSR VR or HksrVrDevSim is already running.\r\nPlease close the existing window before starting a new instance.",
      L"HKSR VR または HksrVrDevSim はすでに実行中です。\r\n既存のウィンドウを閉じてから再起動してください。",
      L"HKSR VR 또는 HksrVrDevSim이 이미 실행 중입니다.\r\n기존 창을 닫은 뒤 다시 시작하세요.",
      L"HKSR VR oder HksrVrDevSim läuft bereits.\r\nBitte schließe zuerst das vorhandene Fenster.",
      L"HKSR VR o HksrVrDevSim ya está en ejecución.\r\nCierra la ventana existente antes de abrir otra.",
      L"HKSR VR ou HksrVrDevSim est déjà en cours d'exécution.\r\nVeuillez fermer la fenêtre existante d'abord.",
      L"HKSR VR atau HksrVrDevSim sudah berjalan.\r\nTutup jendela yang ada terlebih dahulu.",
      L"HKSR VR ou HksrVrDevSim já está em execução.\r\nFeche a janela existente antes de iniciar novamente.",
      L"HKSR VR или HksrVrDevSim уже запущен.\r\nСначала закройте существующее окно.",
      L"HKSR VR หรือ HksrVrDevSim กำลังทำงานอยู่แล้ว\r\nกรุณาปิดหน้าต่างเดิมก่อนเปิดใหม่",
      L"HKSR VR hoặc HksrVrDevSim đang chạy.\r\nVui lòng đóng cửa sổ hiện tại trước khi mở lại."}},
};
// clang-format on

} // namespace

UiLanguage ParseGameLanguageTag(std::string_view tag) noexcept {
    const std::string t = NormalizeTag(tag);
    if (t.empty())
        return UiLanguage::Auto;
    if (t == "cn" || t == "zh-cn" || t == "zh-hans" || t == "zh-sg" || t == "zh")
        return UiLanguage::ZhCn;
    if (t == "cht" || t == "zh-tw" || t == "zh-hant" || t == "zh-hk" || t == "zh-mo")
        return UiLanguage::ZhTw;
    if (t == "en" || t.rfind("en-", 0) == 0)
        return UiLanguage::En;
    if (t == "jp" || t == "ja" || t.rfind("ja-", 0) == 0)
        return UiLanguage::Ja;
    if (t == "kr" || t == "ko" || t.rfind("ko-", 0) == 0)
        return UiLanguage::Ko;
    if (t == "de" || t.rfind("de-", 0) == 0)
        return UiLanguage::De;
    if (t == "es" || t.rfind("es-", 0) == 0)
        return UiLanguage::Es;
    if (t == "fr" || t.rfind("fr-", 0) == 0)
        return UiLanguage::Fr;
    if (t == "id" || t.rfind("id-", 0) == 0)
        return UiLanguage::Id;
    if (t == "pt" || t.rfind("pt-", 0) == 0)
        return UiLanguage::Pt;
    if (t == "ru" || t.rfind("ru-", 0) == 0)
        return UiLanguage::Ru;
    if (t == "th" || t.rfind("th-", 0) == 0)
        return UiLanguage::Th;
    if (t == "vi" || t.rfind("vi-", 0) == 0)
        return UiLanguage::Vi;
    return UiLanguage::Auto;
}

UiLanguage DetectSystemUiLanguage() noexcept {
    const LANGID id = GetUserDefaultUILanguage();
    const WORD primary = PRIMARYLANGID(id);
    const WORD sub = SUBLANGID(id);
    switch (primary) {
    case LANG_CHINESE:
        if (sub == SUBLANG_CHINESE_TRADITIONAL || sub == SUBLANG_CHINESE_HONGKONG || sub == SUBLANG_CHINESE_MACAU)
            return UiLanguage::ZhTw;
        return UiLanguage::ZhCn;
    case LANG_JAPANESE:
        return UiLanguage::Ja;
    case LANG_KOREAN:
        return UiLanguage::Ko;
    case LANG_GERMAN:
        return UiLanguage::De;
    case LANG_SPANISH:
        return UiLanguage::Es;
    case LANG_FRENCH:
        return UiLanguage::Fr;
    case LANG_INDONESIAN:
        return UiLanguage::Id;
    case LANG_PORTUGUESE:
        return UiLanguage::Pt;
    case LANG_RUSSIAN:
        return UiLanguage::Ru;
    case LANG_THAI:
        return UiLanguage::Th;
    case LANG_VIETNAMESE:
        return UiLanguage::Vi;
    default:
        return UiLanguage::En;
    }
}

UiLanguage ResolveEffectiveLanguage(UiLanguage pref, std::uint32_t game_lang_code) noexcept {
    const std::uint32_t p = static_cast<std::uint32_t>(pref);
    if (p >= 1u && p < static_cast<std::uint32_t>(UiLanguage::Count))
        return pref;
    if (game_lang_code >= 1u && game_lang_code < static_cast<std::uint32_t>(UiLanguage::Count))
        return static_cast<UiLanguage>(game_lang_code);
    return DetectSystemUiLanguage();
}

const char* LanguageIniCode(UiLanguage lang) noexcept {
    const std::size_t idx = static_cast<std::size_t>(lang);
    return (idx < std::size(kIniCodes)) ? kIniCodes[idx] : "auto";
}

bool ParseLanguageIniCode(std::string_view val, UiLanguage& out) noexcept {
    const std::string t = NormalizeTag(val);
    if (t.empty())
        return false;
    if (t == "auto" || t == "0") {
        out = UiLanguage::Auto;
        return true;
    }
    const UiLanguage parsed = ParseGameLanguageTag(t);
    if (parsed != UiLanguage::Auto) {
        out = parsed;
        return true;
    }
    // Numeric fallback 1..13
    std::uint32_t num = 0;
    bool all_digits = true;
    for (char c : t) {
        if (c < '0' || c > '9') {
            all_digits = false;
            break;
        }
        num = num * 10u + static_cast<std::uint32_t>(c - '0');
    }
    if (all_digits && num < static_cast<std::uint32_t>(UiLanguage::Count)) {
        out = static_cast<UiLanguage>(num);
        return true;
    }
    return false;
}

const wchar_t* LanguageNativeName(UiLanguage lang) noexcept {
    const std::size_t idx = static_cast<std::size_t>(lang);
    return (idx < std::size(kNativeNames)) ? kNativeNames[idx] : L"English";
}

const wchar_t* Tr(UiStr id, UiLanguage lang) noexcept {
    const std::size_t sid = static_cast<std::size_t>(id);
    if (sid >= static_cast<std::size_t>(UiStr::Count))
        return L"";
    const std::uint32_t li = static_cast<std::uint32_t>(lang);
    const std::size_t col =
        (li >= 1u && li <= kConcreteLangCount) ? static_cast<std::size_t>(li - 1u) : 2u; // fallback En
    const wchar_t* s = kStrings[sid].v[col];
    return s ? s : kStrings[sid].v[2];
}

} // namespace hksr::vr
