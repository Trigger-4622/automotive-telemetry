package shake.core

/** The tests as shipped. They are data: each can be changed, switched off or added to in the app. */
object TestList {
    private fun t(en: String, he: String) = T2(en, he)
    private fun lever(v: Int, en: String, he: String) = Cond("lever", "=", v.toDouble(), fix = t("shift to $en", "העבר ל-$he"))
    private val P = lever(3, "P", "P")
    private val R = lever(2, "R", "R")
    private val N = lever(1, "N", "N")
    private val D = lever(0, "D", "D")
    private val still = Cond("speed", "<", 0.1, fix = t("stand still", "עצור את הרכב"))
    private val running = Cond("rpm", ">", 400.0, fix = t("start the engine", "התנע את המנוע"))
    private val off = Cond("rpm", "<", 1.0, fix = t("switch the engine off, ignition on", "כבה את המנוע, השאר סוויץ' פתוח"))
    private val foot = Cond("pedal", "<", 1.5, fix = t("foot off the accelerator", "רגל מהגז"))
    private val braked = Cond("brake", "=", 1.0, fix = t("hold the brake", "החזק את הבלם"))
    private val warm = Cond("coolant", ">=", 70.0, fix = t("wait until the engine is warm (70 °C)", "חכה שהמנוע יתחמם (70 מעלות)"))
    private val acOff = Cond("ac", "=", 0.0, fix = t("switch the A/C off", "כבה את המזגן"))
    private val acOn = Cond("ac", ">", 0.0, fix = t("switch the A/C on", "הפעל את המזגן"))
    private val locked = Cond("lock", "=", 4.0, fix = t("hold the speed until the gearbox locks", "שמור על מהירות עד שהגיר ננעל"))
    private val pull = Cond("load", "in", 1.2, 1.8, t("press a little more or less: gentle pull", "לחץ מעט יותר או פחות: האצה עדינה"))
    private val light = Cond("load", "in", 0.15, 0.8, t("ease off the pedal, not completely", "הרפה מהדוושה, לא לגמרי"))
    private fun rpm(a: Int, b: Int) = Cond("rpm", "in", a.toDouble(), b.toDouble(), t("bring the revs to $a to $b", "הבא את הסל\"ד ל-$a עד $b"))
    private fun hold(label: String, s: Double, en: String, he: String, vararg c: Cond) = Step(t(en, he), s, c.toList(), "hold", label)
    private fun event(label: String, s: Double, en: String, he: String, vararg c: Cond) = Step(t(en, he), s, c.toList(), "event", label)

    private val inGear = mapOf("P" to P, "N" to N, "D" to D, "R" to R)
    private fun idle(g: String, s: Double, ac: Cond, label: String = g) = when (g) {
        "D", "R" -> hold(label, s, "Shift to $g and hold the brake", "העבר ל-$g והחזק את הבלם", inGear.getValue(g), still, running, foot, braked, warm, ac)
        else -> hold(label, s, "Shift to $g", "העבר ל-$g", inGear.getValue(g), still, running, foot, warm, ac)
    }

    val all: List<TestDef> = listOf(
        TestDef("P1", "parked", t("Noise floor", "רצפת רעש"), t("Ignition on, engine off. Sit still.", "סוויץ' פתוח, מנוע כבוי. שב בלי לזוז."),
            listOf(hold("off", 30.0, "Engine off, ignition on. Sit still.", "מנוע כבוי, סוויץ' פתוח. אל תזוז.", off, still)), sound = true, analysis = "noise"),
        TestDef("P2", "parked", t("Mount check", "בדיקת קיבוע"), t("Knock five times on the bare metal beside the phone, about a second apart.", "נקוש חמש פעמים על המתכת החשופה ליד הטלפון, בערך פעם בשנייה."),
            listOf(event("knocks", 10.0, "Knock five times beside the phone", "נקוש חמש פעמים ליד הטלפון")), analysis = "knocks"),
        TestDef("P3", "parked", t("Sync blips", "לחיצות סנכרון"), t("In P, three short presses to about 2,000 rpm, two seconds apart.", "ב-P, שלוש לחיצות גז קצרות עד כ-2,000 סל\"ד, במרווח שתי שניות."),
            listOf(event("blips", 12.0, "Blip the throttle three times", "לחץ על הגז שלוש פעמים", P, still, running)), sound = true, analysis = "blips"),
        TestDef("P4", "parked", t("Idle in every gear", "סרק בכל הילוך"), t("A minute each in P, N, D, R and back again. Handbrake on, foot on the brake.", "דקה בכל אחד מ-P, N, D, R ובחזרה. בלם יד משוך, רגל על הבלם."),
            listOf("P", "N", "D", "R", "R", "D", "N", "P").map { idle(it, 60.0, acOff) }, sound = true, analysis = "idle"),
        TestDef("P5", "parked", t("Idle with the A/C on", "סרק עם מזגן"), t("P and D with the A/C running.", "P ו-D כשהמזגן פועל."),
            listOf(idle("P", 45.0, acOn), idle("D", 45.0, acOn)), sound = true, analysis = "idle"),
        TestDef("P6", "parked", t("Slow rev sweep", "עליית סל\"ד איטית"), t("In P, raise the revs smoothly from idle to 3,000 and back, in 45 seconds.", "ב-P, העלה את הסל\"ד בהדרגה מסרק עד 3,000 ובחזרה, ב-45 שניות."),
            listOf(event("sweep", 45.0, "Raise the revs slowly to 3,000 and back down", "העלה לאט את הסל\"ד ל-3,000 ובחזרה", P, still, running, warm)), repeat = 2, sound = true, analysis = "sweep"),

        TestDef("D1", "driving", t("Gentle pull at 1,400", "האצה עדינה ב-1,400"), t("A quiet, smooth, dry road. Any stretch that qualifies counts.", "כביש שקט, חלק ויבש. כל קטע שמתאים נספר."),
            listOf(hold("pull1400", 20.0, "Gentle pull at 1,400 rpm", "האצה עדינה ב-1,400 סל\"ד", rpm(1380, 1470), locked, pull)), repeat = 3, needsBox = true, analysis = "pull"),
        TestDef("D2", "driving", t("Same revs, light pedal", "אותו סל\"ד, דוושה קלה"), t("Hold 1,400 rpm with as little pedal as it takes.", "החזק 1,400 סל\"ד עם מינימום גז."),
            listOf(hold("light1400", 20.0, "1,400 rpm with a light pedal", "1,400 סל\"ד עם דוושה קלה", rpm(1380, 1470), locked, light)), repeat = 3, needsBox = true, analysis = "pull"),
        TestDef("D3", "driving", t("Gentle pull at 1,800", "האצה עדינה ב-1,800"), t("Manual mode makes this easier.", "במצב ידני זה קל יותר."),
            listOf(hold("pull1800", 20.0, "Gentle pull at 1,800 rpm", "האצה עדינה ב-1,800 סל\"ד", rpm(1750, 1850), locked, pull)), repeat = 3, needsBox = true, analysis = "pull"),
        TestDef("D4", "driving", t("Slow pull, 1,100 to 2,000", "האצה איטית, 1,100 עד 2,000"), t("Hold the pedal still and let the revs climb.", "החזק את הדוושה קבועה ותן לסל\"ד לעלות."),
            listOf(hold("climb", 15.0, "Steady pedal, let the revs climb to 2,000", "דוושה קבועה, תן לסל\"ד לעלות ל-2,000", rpm(1100, 2000), locked, Cond("load", ">", 0.8))), repeat = 3, needsBox = true, analysis = "sweep"),
        TestDef("D5", "driving", t("Gentle braking to a stop", "בלימה עדינה לעצירה"), t("From 40 km/h, smoothly, five times.", "מ-40 קמ\"ש, בעדינות, חמש פעמים."),
            listOf(hold("brake", 5.0, "Brake gently to a stop", "בלום בעדינות עד עצירה", Cond("brake", "=", 1.0, fix = t("brake gently", "בלום בעדינות")), Cond("speed", "in", 0.5, 42.0, t("drive at 40 first", "סע קודם ב-40")))), repeat = 5, settle = 0.0, analysis = "brake"),

        TestDef("E1", "extra", t("Every start", "כל התנעה"), t("Recorded by itself: from the ignition on to two minutes after the engine fires.", "נרשם מעצמו: מפתיחת הסוויץ' עד שתי דקות אחרי ההתנעה."),
            listOf(event("start", 120.0, "Start the engine", "התנע את המנוע")), sound = true, analysis = "start"),
        TestDef("E2", "extra", t("Hot restart", "התנעה חוזרת חמה"), t("After a warm drive: engine off 20 to 30 minutes, start it, idle three minutes in P.", "אחרי נסיעה חמה: מנוע כבוי 20 עד 30 דקות, התנע, שלוש דקות סרק ב-P."),
            listOf(event("restart", 180.0, "Start the engine and let it idle in P", "התנע והשאר בסרק ב-P")), sound = true, analysis = "start"),
        TestDef("E3", "extra", t("Gear engagement", "שילוב הילוכים"), t("P, R, N, D, N, five seconds each, five rounds, brake held.", "P, R, N, D, N, חמש שניות כל אחד, חמישה סבבים, בלם לחוץ."),
            listOf("P" to P, "R" to R, "N" to N, "D" to D, "N" to N).map { (g, c) -> hold(g, 5.0, "Shift to $g", "העבר ל-$g", c, still, running, braked) }, repeat = 5, settle = 0.0, analysis = "engage"),
        TestDef("E4", "extra", t("Load steps", "עומסים חשמליים"), t("Switch each load on for 20 seconds and off for 20: lights, rear defogger, blower, A/C.", "הפעל כל צרכן ל-20 שניות וכבה ל-20: אורות, מפשיר אחורי, מפוח, מזגן."),
            listOf("lights" to t("Lights", "אורות"), "defogger" to t("Rear defogger", "מפשיר אחורי"), "blower" to t("Blower on full", "מפוח מלא"), "ac" to t("A/C", "מזגן")).flatMap { (k, n) ->
                listOf(event("$k on", 20.0, "${n.en} on", "הפעל ${n.he}", still, running), event("$k off", 20.0, "${n.en} off", "כבה ${n.he}", still, running)) }, repeat = 3, settle = 0.0, analysis = "load"),
        TestDef("E5", "extra", t("Blips to 3,000", "לחיצות עד 3,000"), t("In P, five quick presses to 3,000 rpm.", "ב-P, חמש לחיצות מהירות עד 3,000 סל\"ד."),
            listOf(event("blips", 20.0, "Five quick blips to 3,000", "חמש לחיצות מהירות עד 3,000", P, still, running, warm)), sound = true, analysis = "blips"),
        TestDef("E6", "extra", t("Coast", "גלישה"), t("Foot off in D, from 70 down to 25 km/h.", "רגל מהגז ב-D, מ-70 עד 25 קמ\"ש."),
            listOf(hold("coast", 10.0, "Foot off and let it coast", "הרפה מהגז ותן לרכב לגלוש", D, Cond("speed", "in", 25.0, 72.0, t("reach 70 first", "הגע קודם ל-70")), foot, Cond("brake", "=", 0.0, fix = t("no brake", "בלי בלם")))), repeat = 5, needsBox = true, analysis = "coast"),
        TestDef("E7", "extra", t("Steady speed", "מהירות קבועה"), t("50 and 80 km/h for a minute each, then gentle bends both ways.", "50 ו-80 קמ\"ש, דקה כל אחת, ואז פניות עדינות לשני הצדדים."),
            listOf(hold("50", 60.0, "Hold 50", "החזק 50", Cond("speed", "in", 46.0, 54.0, t("hold 50", "החזק 50"))), hold("80", 60.0, "Hold 80", "החזק 80", Cond("speed", "in", 76.0, 84.0, t("hold 80", "החזק 80")))), sound = true, analysis = "steady"),

        TestDef("S1", "phone", t("Cranking by the magnetic field", "התנעה לפי השדה המגנטי"), t("Lay the phone on the battery beside the thick cable and clear of the belts, then have someone start the car. The starter's current moves the field: a weak cylinder is a smaller dip.",
            "הנח את הטלפון על המצבר ליד הכבל העבה, רחוק מהרצועות, ובקש ממישהו להתניע. זרם המתנע מזיז את השדה: צילינדר חלש הוא שקע קטן יותר."),
            listOf(event("crank", 20.0, "Start the engine now", "התנע עכשיו")), repeat = 1, sound = true, analysis = "crank", place = "battery"),
        TestDef("S2", "phone", t("Bounce each corner", "הקפצת כל פינה"), t("Phone flat on the floor. Push the body down hard over one wheel three times, then let go.", "הטלפון שטוח על הרצפה. לחץ חזק על המרכב מעל גלגל אחד שלוש פעמים ואז שחרר."),
            listOf("front left" to "קדמי שמאל", "front right" to "קדמי ימין", "rear left" to "אחורי שמאל", "rear right" to "אחורי ימין").map { (e, h) -> event(e, 12.0, "Bounce the $e corner", "הקפץ את הפינה: $h") }, settle = 0.0, analysis = "bounce"),
        TestDef("S3", "phone", t("Speed sweep for the wheels", "בדיקת גלגלים לפי מהירות"), t("From 40 to 100 km/h slowly with a light pedal, on a smooth road.", "מ-40 עד 100 קמ\"ש לאט עם דוושה קלה, על כביש חלק."),
            listOf(hold("wheels", 40.0, "Speed up slowly from 40 to 100", "האץ לאט מ-40 עד 100", Cond("speed", "in", 40.0, 102.0, t("drive between 40 and 100", "סע בין 40 ל-100")))), sound = true, analysis = "steady"),
        TestDef("S4", "phone", t("Firm braking", "בלימה חזקה"), t("Only with nobody behind you: from 80 to 20 km/h, firmly but not hard.", "רק כשאין אף אחד מאחור: מ-80 עד 20 קמ\"ש, בלימה יציבה ולא חזקה מדי."),
            listOf(hold("brake", 4.0, "Brake firmly from 80 to 20", "בלום ביציבות מ-80 עד 20", Cond("brake", "=", 1.0, fix = t("reach 80, then brake", "הגע ל-80 ואז בלום")), Cond("speed", "in", 18.0, 85.0))), repeat = 3, settle = 0.0, analysis = "brake"),
        TestDef("S5", "phone", t("Full-lock circles", "סיבובים בהגה מלא"), t("Empty car park, walking pace: one circle left, one right.", "חניון ריק, בקצב הליכה: סיבוב שמאלה וסיבוב ימינה."),
            listOf(event("left", 25.0, "Circle to the left", "סיבוב שמאלה"), event("right", 25.0, "Circle to the right", "סיבוב ימינה")), sound = true, analysis = "spikes"),
        TestDef("S6", "phone", t("Speed bump", "פס האטה"), t("Three times over the same bump at about 15 km/h.", "שלוש פעמים מעל אותו פס האטה, בערך ב-15 קמ\"ש."),
            listOf(event("bump", 15.0, "Drive over the bump", "עבור על פס ההאטה")), repeat = 3, sound = true, analysis = "spikes"),
        TestDef("A1", "phone", t("Sound at the tailpipe", "קול ליד המפלט"), t("Warm idle in P. Phone beside the tailpipe, out of the stream, at the same distance every time.", "סרק חם ב-P. הטלפון ליד המפלט, מחוץ לזרם הגזים, תמיד באותו מרחק."),
            listOf(event("exhaust", 60.0, "Hold the phone still beside the tailpipe", "החזק את הטלפון יציב ליד המפלט")), sound = true, analysis = "sound", place = "tailpipe"),
        TestDef("A2", "phone", t("Sound, left side of the engine", "קול, צד שמאל של המנוע"), t("Bonnet open, clear of belts and fans. Cylinders 2 and 4.", "מכסה מנוע פתוח, רחוק מרצועות ומאווררים. צילינדרים 2 ו-4."),
            listOf(event("left", 60.0, "Hold the phone on the left side", "החזק את הטלפון בצד שמאל")), sound = true, analysis = "sound", place = "engine left"),
        TestDef("A3", "phone", t("Sound, right side of the engine", "קול, צד ימין של המנוע"), t("Bonnet open, clear of belts and fans. Cylinders 1 and 3.", "מכסה מנוע פתוח, רחוק מרצועות ומאווררים. צילינדרים 1 ו-3."),
            listOf(event("right", 60.0, "Hold the phone on the right side", "החזק את הטלפון בצד ימין")), sound = true, analysis = "sound", place = "engine right"),
    )
}
