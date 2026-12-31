package shake.core

/** The 2010 Legacy B4 (BM) as its recordings show it. Every row can be changed in the settings. */
object Defaults {
    private fun s(key: String, en: String, he: String, id: Int, start: Int, bits: Int, scale: Double = 1.0, offset: Double = 0.0, unit: String = "",
                  signed: Boolean = false, big: Boolean = false, live: Boolean = false) = SignalDef(key, T2(en, he), id, start, bits, scale, offset, signed, big, unit, live)

    val signals = listOf(
        s("rpm", "Engine speed", "סל\"ד מנוע", 0x231, 0, 16, unit = "rpm", live = true),
        s("pedal", "Accelerator pedal", "דוושת גז", 0x231, 16, 8, 0.212, unit = "%", live = true),
        s("throttle", "Throttle", "מצערת", 0x232, 40, 8, 0.2656, 10.26, "%"),
        s("turbine", "Gearbox input speed", "מהירות כניסת גיר", 0x253, 0, 16, unit = "rpm", live = true),
        s("lever", "Gear lever", "ידית הילוכים", 0x253, 28, 2, live = true),
        s("lock", "Lock-up", "נעילת ממיר", 0x253, 36, 3, live = true),
        s("speed", "Road speed", "מהירות", 0x333, 0, 16, 0.05625, unit = "km/h", live = true),
        s("wheelFL", "Wheel, front left", "גלגל קדמי שמאל", 0x334, 0, 16, 0.05625, unit = "km/h"),
        s("wheelFR", "Wheel, front right", "גלגל קדמי ימין", 0x334, 16, 16, 0.05625, unit = "km/h"),
        s("wheelRL", "Wheel, rear left", "גלגל אחורי שמאל", 0x334, 32, 16, 0.05625, unit = "km/h"),
        s("wheelRR", "Wheel, rear right", "גלגל אחורי ימין", 0x334, 48, 16, 0.05625, unit = "km/h"),
        s("brake", "Brake pedal", "דוושת בלם", 0x235, 51, 1, live = true),
        s("ac", "A/C request", "בקשת מזגן", 0x291, 0, 2, live = true),
        s("coolant", "Coolant", "מי קירור", 0x451, 24, 8, 1.0, -40.0, "°C", live = true),
        s("fuel", "Fuel quantity (raw)", "כמות דלק (גולמי)", 0x451, 0, 16),
        s("compressor", "A/C compressor", "מדחס מזגן", 0x231, 56, 1), s("starter", "Starter", "מתנע", 0x231, 59, 1),
        s("torque", "Engine torque", "מומנט מנוע", 0x231, 40, 12, 0.1, -160.0, "Nm"), s("fuelCut", "Fuel cut", "ניתוק דלק", 0x232, 60, 1),
        s("manualGear", "Manual gear", "הילוך ידני", 0x253, 24, 4), s("cvtMode", "CVT mode", "מצב CVT", 0x253, 16, 8), s("cvtTemp", "CVT fluid", "שמן CVT", 0x253, 40, 8, 1.0, -40.0, "°C"),
        s("ratio", "CVT ratio", "יחס CVT", 0x252, 0, 8, 0.0273, -0.01), s("brakePressure", "Brake pressure (raw)", "לחץ בלם (גולמי)", 0x333, 16, 8),
        s("latG", "Sideways g", "תאוצה צידית", 0x331, 48, 8, 0.02, 0.0, "g", signed = true), s("lonG", "Front-to-back g", "תאוצה אורכית", 0x333, 24, 8, -0.0117, 0.0, "g", signed = true),
        s("yaw", "Turn rate", "קצב סיבוב", 0x331, 16, 16, 0.2697, 0.0, "°/s", signed = true), s("steering", "Steering", "הגה", 0x002, 7, 16, 0.1, 0.0, "°", signed = true, big = true),
        s("outside", "Outside air", "אוויר חוץ", 0x491, 0, 8, 0.5, -40.0, "°C"), s("odometer", "Odometer", "מד מרחק", 0x491, 40, 24, 0.1, 0.0, "km"), s("fuelLevel", "Fuel level", "מפלס דלק", 0x706, 0, 8, 0.545206, -8.132792, "%"),
        s("lowBeam", "Low beam", "אורות נמוכים", 0x351, 45, 1), s("defogger", "Rear defogger", "מפשיר אחורי", 0x351, 55, 1), s("blower", "Blower", "מפוח", 0x291, 1, 3),
    )
    val ratios = listOf(RatioDef("load", T2("Load index", "מדד עומס"), "fuel", "rpm"))

    private fun p(key: String, en: String, he: String, pid: Int, bytes: Int, scale: Double, offset: Double = 0.0, unit: String = "") = AskedDef(key, T2(en, he), pid = pid, bytes = bytes, scale = scale, offset = offset, unit = unit)
    private fun m(key: String, en: String, he: String, addr: Int, bytes: Int, scale: Double, offset: Double = 0.0, unit: String = "") = AskedDef(key, T2(en, he), ssm = addr, bytes = bytes, scale = scale, offset = offset, unit = unit)
    private const val PC = 100.0 / 128

    val asked = listOf(
        p("stft", "Fuel trim, now", "תיקון דלק רגעי", 0x06, 1, PC, -100.0, "%"), p("ltft", "Fuel trim, learned", "תיקון דלק נלמד", 0x07, 1, PC, -100.0, "%"),
        p("map", "Manifold pressure", "לחץ סעפת", 0x0B, 1, 1.0, 0.0, "kPa"), p("timing", "Ignition timing", "קידום הצתה", 0x0E, 1, 0.5, -64.0, "°"), p("iat", "Intake air", "אוויר יניקה", 0x0F, 1, 1.0, -40.0, "°C"),
        p("maf", "Air flow", "זרימת אוויר", 0x10, 2, 0.01, 0.0, "g/s"), p("runTime", "Run time", "זמן ריצה", 0x1F, 2, 1.0, 0.0, "s"), p("purge", "Purge", "ניקוי אדים", 0x2E, 1, 100.0 / 255, 0.0, "%"),
        p("clearedKm", "Since codes were cleared", "מאז איפוס קודים", 0x31, 2, 1.0, 0.0, "km"), p("baro", "Barometric pressure", "לחץ ברומטרי", 0x33, 1, 1.0, 0.0, "kPa"),
        p("wbLambda", "Lambda, wide band", "למבדה", 0x34, 2, 2.0 / 65536), p("volts", "Module voltage", "מתח", 0x42, 2, 0.001, 0.0, "V"), p("cmdLambda", "Lambda asked for", "למבדה מבוקשת", 0x44, 2, 2.0 / 65536),
        p("fuelSystem", "Fuel system status", "מצב מערכת דלק", 0x03, 1, 1.0),
        m("afCorr", "A/F correction", "תיקון תערובת", 9, 1, PC, -100.0, "%"), m("afLearn", "A/F learning", "למידת תערובת", 10, 1, PC, -100.0, "%"), m("ssmMap", "Manifold pressure", "לחץ סעפת", 13, 1, 1.0, 0.0, "kPa"),
        m("ssmTiming", "Ignition timing", "קידום הצתה", 17, 1, 0.5, -64.0, "°"), m("ssmIat", "Intake air", "אוויר יניקה", 18, 1, 1.0, -40.0, "°C"), m("ssmVolts", "Battery", "מצבר", 28, 1, 0.08, 0.0, "V"),
        m("injPulse", "Injector pulse", "פולס מזרק", 32, 1, 0.256, 0.0, "ms"), m("learnedTiming", "Learned timing", "קידום נלמד", 40, 1, 0.5, -64.0, "°"), m("cpc", "Purge valve", "שסתום אדים", 50, 1, 100.0 / 255, 0.0, "%"),
        m("vvtR", "Intake cam, right", "גל זיזים ימין", 60, 1, 1.0, -50.0, "°"), m("vvtL", "Intake cam, left", "גל זיזים שמאל", 61, 1, 1.0, -50.0, "°"), m("ocvR", "Oil valve, right", "שסתום שמן ימין", 62, 1, 100.0 / 255, 0.0, "%"), m("ocvL", "Oil valve, left", "שסתום שמן שמאל", 63, 1, 100.0 / 255, 0.0, "%"),
        m("lambda", "Lambda", "למבדה", 70, 1, 1.0 / 128), m("rough1", "Roughness, cylinder 1", "חוסר איזון צילינדר 1", 206, 1, 1.0), m("rough2", "Roughness, cylinder 2", "חוסר איזון צילינדר 2", 207, 1, 1.0),
        m("rough3", "Roughness, cylinder 3", "חוסר איזון צילינדר 3", 216, 1, 1.0), m("rough4", "Roughness, cylinder 4", "חוסר איזון צילינדר 4", 217, 1, 1.0), m("fineKnock", "Fine knock correction", "תיקון נקישות", 409, 1, 0.25, -32.0, "°"),
        m("battAmps", "Battery current", "זרם מצבר", 625, 1, 1.0, -128.0, "A"), m("battTemp", "Battery temperature", "טמפרטורת מצבר", 627, 1, 1.0, -40.0, "°C"), m("egr", "EGR steps", "צעדי EGR", 57, 1, 1.0), m("altDuty", "Alternator duty", "עומס אלטרנטור", 58, 1, 1.0, 0.0, "%"),
    )
}
