//! Edits the same user.db tables and stores the same normalized words as core/src/UserStore.cpp.
use rusqlite::{params, Connection, OptionalExtension, TransactionBehavior};
use serde::Serialize;
use std::path::Path;
use std::time::Duration;

pub const MAX_PERSONAL_WORDS: usize = 500;

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct PersonalWord {
    pub text: String,
    pub spelling: String,
}

const SYLLABLES: &[&str] = &[
    "a", "ai", "an", "ang", "ao", "ba", "bai", "ban", "bang", "bao", "bei", "ben", "beng", "bi",
    "bian", "biao", "bie", "bin", "bing", "bo", "bu", "ca", "cai", "can", "cang", "cao", "ce",
    "cen", "ceng", "cha", "chai", "chan", "chang", "chao", "che", "chen", "cheng", "chi", "chong",
    "chou", "chu", "chua", "chuai", "chuan", "chuang", "chui", "chun", "chuo", "ci", "cong", "cou",
    "cu", "cuan", "cui", "cun", "cuo", "da", "dai", "dan", "dang", "dao", "de", "dei", "den",
    "deng", "di", "dia", "dian", "diao", "die", "ding", "diu", "dong", "dou", "du", "duan", "dui",
    "dun", "duo", "e", "ei", "en", "eng", "er", "fa", "fan", "fang", "fei", "fen", "feng", "fo",
    "fou", "fu", "ga", "gai", "gan", "gang", "gao", "ge", "gei", "gen", "geng", "gong", "gou",
    "gu", "gua", "guai", "guan", "guang", "gui", "gun", "guo", "ha", "hai", "han", "hang", "hao",
    "he", "hei", "hen", "heng", "hm", "hng", "hong", "hou", "hu", "hua", "huai", "huan", "huang",
    "hui", "hun", "huo", "ji", "jia", "jian", "jiang", "jiao", "jie", "jin", "jing", "jiong",
    "jiu", "ju", "juan", "jue", "jun", "ka", "kai", "kan", "kang", "kao", "ke", "kei", "ken",
    "keng", "kong", "kou", "ku", "kua", "kuai", "kuan", "kuang", "kui", "kun", "kuo", "la", "lai",
    "lan", "lang", "lao", "le", "lei", "leng", "li", "lia", "lian", "liang", "liao", "lie", "lin",
    "ling", "liu", "lo", "long", "lou", "lu", "luan", "lun", "luo", "lv", "lve", "m", "ma", "mai",
    "man", "mang", "mao", "me", "mei", "men", "meng", "mi", "mian", "miao", "mie", "min", "ming",
    "miu", "mo", "mou", "mu", "n", "na", "nai", "nan", "nang", "nao", "ne", "nei", "nen", "neng",
    "ng", "ni", "nian", "niang", "niao", "nie", "nin", "ning", "niu", "nong", "nou", "nu", "nuan",
    "nuo", "nv", "nve", "o", "ou", "pa", "pai", "pan", "pang", "pao", "pei", "pen", "peng", "pi",
    "pian", "piao", "pie", "pin", "ping", "po", "pou", "pu", "qi", "qia", "qian", "qiang", "qiao",
    "qie", "qin", "qing", "qiong", "qiu", "qu", "quan", "que", "qun", "ran", "rang", "rao", "re",
    "ren", "reng", "ri", "rong", "rou", "ru", "rua", "ruan", "rui", "run", "ruo", "sa", "sai",
    "san", "sang", "sao", "se", "sen", "seng", "sha", "shai", "shan", "shang", "shao", "she",
    "shei", "shen", "sheng", "shi", "shou", "shu", "shua", "shuai", "shuan", "shuang", "shui",
    "shun", "shuo", "si", "song", "sou", "su", "suan", "sui", "sun", "suo", "ta", "tai", "tan",
    "tang", "tao", "te", "teng", "ti", "tian", "tiao", "tie", "ting", "tong", "tou", "tu", "tuan",
    "tui", "tun", "tuo", "wa", "wai", "wan", "wang", "wei", "wen", "weng", "wo", "wu", "xi", "xia",
    "xian", "xiang", "xiao", "xie", "xin", "xing", "xiong", "xiu", "xu", "xuan", "xue", "xun",
    "ya", "yan", "yang", "yao", "ye", "yi", "yin", "ying", "yo", "yong", "you", "yu", "yuan",
    "yue", "yun", "za", "zai", "zan", "zang", "zao", "ze", "zei", "zen", "zeng", "zha", "zhai",
    "zhan", "zhang", "zhao", "zhe", "zhei", "zhen", "zheng", "zhi", "zhong", "zhou", "zhu", "zhua",
    "zhuai", "zhuan", "zhuang", "zhui", "zhun", "zhuo", "zi", "zong", "zou", "zu", "zuan", "zui",
    "zun", "zuo", "biang",
];

fn is_han(cp: u32) -> bool {
    (0x4E00..=0x9FFF).contains(&cp)
        || (0x3400..=0x4DBF).contains(&cp)
        || (0x20000..=0x2A6DF).contains(&cp)
        || (0x2A700..=0x2B73F).contains(&cp)
        || (0x2B740..=0x2B81F).contains(&cp)
        || (0x2B820..=0x2CEAF).contains(&cp)
        || (0xF900..=0xFAFF).contains(&cp)
        || (0x2F800..=0x2FA1F).contains(&cp)
}

fn trim_ascii(value: &str) -> &str {
    value.trim_matches(|c| matches!(c, ' ' | '\t' | '\r' | '\n'))
}

/// PinyinCode::normalize: lower-case ASCII, u:/ü → v, space and ’ → apostrophe.
fn normalize(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    let mut chars = input.chars().peekable();
    while let Some(c) = chars.next() {
        match c {
            'u' | 'U' if chars.peek() == Some(&':') => {
                chars.next();
                out.push('v');
            }
            'A'..='Z' => out.push(c.to_ascii_lowercase()),
            ' ' | '\u{2019}' => out.push('\''),
            '\u{00FC}' => out.push('v'),
            _ => out.push(c),
        }
    }
    out
}

/// Returns the stored (text, spelling) pair or the same user-facing message as the C++ core.
pub fn validate(raw_text: &str, raw_spelling: &str) -> Result<PersonalWord, &'static str> {
    let text = trim_ascii(raw_text);
    if text.is_empty() || text.len() > 128 {
        return Err("词语需包含1–32个汉字");
    }
    let han = text.chars().count();
    if !text.chars().all(|c| is_han(c as u32)) || !(1..=32).contains(&han) {
        return Err("词语只支持1–32个汉字，请勿包含空格、英文或标点");
    }
    let normalized = normalize(trim_ascii(raw_spelling));
    let parts: Vec<&str> = normalized
        .split(['\'', ' ', '\t'])
        .filter(|p| !p.is_empty())
        .collect();
    if parts.len() != han {
        return Err("每个汉字需填写一个完整拼音音节，用空格分隔");
    }
    if parts.iter().any(|part| !SYLLABLES.contains(part)) {
        return Err("请填写合法的完整拼音，不带声调；ü也可写成v");
    }
    Ok(PersonalWord {
        text: text.to_string(),
        spelling: parts.join(" "),
    })
}

fn open(path: &Path) -> Result<Connection, String> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent).map_err(|_| "无法创建数据目录".to_string())?;
    }
    let conn = Connection::open(path).map_err(|_| "无法打开个人词典".to_string())?;
    // The IME may hold the file open; wait briefly instead of failing on a transient lock.
    conn.busy_timeout(Duration::from_secs(3))
        .map_err(|_| "无法打开个人词典".to_string())?;
    conn.execute_batch(
        "CREATE TABLE IF NOT EXISTS user_freq (text TEXT PRIMARY KEY, count INTEGER NOT NULL, updatedAt INTEGER NOT NULL);
         CREATE TABLE IF NOT EXISTS personal_words (id INTEGER PRIMARY KEY AUTOINCREMENT, text TEXT NOT NULL, spelling TEXT NOT NULL, UNIQUE(text, spelling));",
    )
    .map_err(|_| "个人词典数据无效".to_string())?;
    Ok(conn)
}

/// Newest first, at most 500 rows — the same window the IME loads.
pub fn list(path: &Path) -> Result<Vec<PersonalWord>, String> {
    let conn = open(path)?;
    let mut stmt = conn
        .prepare("SELECT text, spelling FROM personal_words ORDER BY id DESC LIMIT 500")
        .map_err(|_| "读取个人词典失败".to_string())?;
    let rows = stmt
        .query_map([], |row| {
            Ok(PersonalWord {
                text: row.get(0)?,
                spelling: row.get(1)?,
            })
        })
        .map_err(|_| "读取个人词典失败".to_string())?;
    rows.collect::<Result<Vec<_>, _>>()
        .map_err(|_| "读取个人词典失败".to_string())
}

pub fn add(path: &Path, text: &str, spelling: &str) -> Result<Vec<PersonalWord>, String> {
    let word = validate(text, spelling).map_err(str::to_string)?;
    let mut conn = open(path)?;
    let transaction = conn
        .transaction_with_behavior(TransactionBehavior::Immediate)
        .map_err(|_| "保存个人词库失败".to_string())?;
    let exists = transaction
        .query_row(
            "SELECT 1 FROM personal_words WHERE text = ?1 AND spelling = ?2",
            params![word.text, word.spelling],
            |_| Ok(()),
        )
        .optional()
        .map_err(|_| "读取个人词典失败".to_string())?
        .is_some();
    if !exists {
        let count: i64 = transaction
            .query_row("SELECT COUNT(*) FROM personal_words", [], |row| row.get(0))
            .map_err(|_| "读取个人词典失败".to_string())?;
        if count as usize >= MAX_PERSONAL_WORDS {
            return Err("最多保存500条，请先删除不用的词语".to_string());
        }
        transaction
            .execute(
                "INSERT OR IGNORE INTO personal_words(text, spelling) VALUES(?1, ?2)",
                params![word.text, word.spelling],
            )
            .map_err(|_| "保存个人词典失败".to_string())?;
    }
    transaction
        .commit()
        .map_err(|_| "保存个人词库失败".to_string())?;
    drop(conn);
    list(path)
}

pub fn remove(path: &Path, text: &str, spelling: &str) -> Result<Vec<PersonalWord>, String> {
    let conn = open(path)?;
    conn.execute(
        "DELETE FROM personal_words WHERE text = ?1 AND spelling = ?2",
        params![text, spelling],
    )
    .map_err(|_| "删除失败，请重试".to_string())?;
    drop(conn);
    list(path)
}

pub fn forget(path: &Path, text: &str) -> Result<bool, String> {
    let word = text.trim();
    if word.is_empty() || word.chars().count() > 128 {
        return Err("请输入要忘记词频的词语".into());
    }
    open(path)?
        .execute("DELETE FROM user_freq WHERE text = ?1", [word])
        .map(|removed| removed != 0)
        .map_err(|_| "重置词频失败".to_string())
}

pub fn clear_learning(path: &Path) -> Result<(), String> {
    open(path)?
        .execute("DELETE FROM user_freq", [])
        .map(|_| ())
        .map_err(|_| "清除学习记录失败".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    struct TempDb(std::path::PathBuf);
    impl TempDb {
        fn new(name: &str) -> Self {
            let dir = std::env::temp_dir()
                .join(format!("fangcun-personal-{name}-{}", std::process::id()));
            let _ = std::fs::remove_dir_all(&dir);
            Self(dir.join("user.db"))
        }
    }
    impl Drop for TempDb {
        fn drop(&mut self) {
            if let Some(dir) = self.0.parent() {
                let _ = std::fs::remove_dir_all(dir);
            }
        }
    }

    #[test]
    fn validation_matches_the_cpp_core_messages_and_normalization() {
        assert_eq!(
            validate(" 方寸测试 ", "Fang CUN ce shi").unwrap(),
            PersonalWord {
                text: "方寸测试".into(),
                spelling: "fang cun ce shi".into()
            }
        );
        assert_eq!(validate("绿色", "lü se").unwrap().spelling, "lv se");
        assert_eq!(validate("绿色", "lu:'se").unwrap().spelling, "lv se");
        assert_eq!(validate("绿色", "lv\u{2019}se").unwrap().spelling, "lv se");
        assert_eq!(validate("", "a"), Err("词语需包含1–32个汉字"));
        assert_eq!(
            validate("方寸A", "fang cun a"),
            Err("词语只支持1–32个汉字，请勿包含空格、英文或标点")
        );
        assert_eq!(
            validate("方 寸", "fang cun"),
            Err("词语只支持1–32个汉字，请勿包含空格、英文或标点")
        );
        assert_eq!(
            validate("方寸", "fang"),
            Err("每个汉字需填写一个完整拼音音节，用空格分隔")
        );
        assert_eq!(
            validate("方寸", "fang cuu"),
            Err("请填写合法的完整拼音，不带声调；ü也可写成v")
        );
        // 33 characters (99 bytes) fail the character count; over 128 bytes fails the byte limit first.
        assert_eq!(
            validate(&"字".repeat(33), &"zi ".repeat(33)),
            Err("词语只支持1–32个汉字，请勿包含空格、英文或标点")
        );
        assert_eq!(
            validate(&"字".repeat(43), &"zi ".repeat(43)),
            Err("词语需包含1–32个汉字")
        );
        assert!(validate(&"字".repeat(32), &"zi ".repeat(32)).is_ok());
    }

    #[test]
    fn forget_resets_only_the_selected_frequency() {
        let db = TempDb::new("forget");
        add(&db.0, "净空", "jing kong").unwrap();
        let conn = open(&db.0).unwrap();
        conn.execute("INSERT INTO user_freq VALUES ('净空', 5, 123), ('电缆桥架', 7, 456)", []).unwrap();
        assert!(forget(&db.0, " 净空 ").unwrap());
        assert!(!forget(&db.0, "净空").unwrap());
        assert_eq!(list(&db.0).unwrap()[0].text, "净空");
        assert_eq!(conn.query_row("SELECT count FROM user_freq WHERE text='电缆桥架'", [], |r| r.get::<_, i64>(0)).unwrap(), 7);
    }

    #[test]
    fn clearing_learning_preserves_personal_words() {
        let db = TempDb::new("clear-learning");
        add(&db.0, "方寸", "fang cun").unwrap();
        let conn = open(&db.0).unwrap();
        conn.execute(
            "INSERT INTO user_freq(text, count, updatedAt) VALUES ('方寸', 4, 123)",
            [],
        )
        .unwrap();
        clear_learning(&db.0).unwrap();
        let count: i64 = conn
            .query_row("SELECT COUNT(*) FROM user_freq", [], |row| row.get(0))
            .unwrap();
        assert_eq!(count, 0);
        assert_eq!(
            list(&db.0).unwrap(),
            vec![PersonalWord {
                text: "方寸".into(),
                spelling: "fang cun".into()
            }]
        );
    }

    #[test]
    fn add_list_remove_share_the_ime_table_and_limits() {
        let db = TempDb::new("crud");
        assert!(list(&db.0).unwrap().is_empty());
        let words = add(&db.0, "方寸测试", "fang cun ce shi").unwrap();
        assert_eq!(words.len(), 1);
        // Duplicate add is a no-op success, like UserStore::addPersonalWord.
        assert_eq!(add(&db.0, "方寸测试", "FANG cun ce shi").unwrap().len(), 1);
        let words = add(&db.0, "锦鹤", "jin he").unwrap();
        assert_eq!(
            words[0].text, "锦鹤",
            "Newest first, matching the IME's load order"
        );
        assert!(add(&db.0, "abc", "a b c").is_err());
        let words = remove(&db.0, "方寸测试", "fang cun ce shi").unwrap();
        assert_eq!(
            words,
            vec![PersonalWord {
                text: "锦鹤".into(),
                spelling: "jin he".into()
            }]
        );
        // Fill to the limit using generated two-character words.
        let conn = open(&db.0).unwrap();
        for i in 0..(MAX_PERSONAL_WORDS - 1) {
            conn.execute(
                "INSERT INTO personal_words(text, spelling) VALUES(?1, 'fang cun')",
                params![format!("方寸{i}")],
            )
            .unwrap();
        }
        drop(conn);
        assert_eq!(
            add(&db.0, "山水", "shan shui").unwrap_err(),
            "最多保存500条，请先删除不用的词语"
        );
        assert_eq!(
            add(&db.0, "锦鹤", "jin he").unwrap().len(),
            500,
            "Re-adding an existing word still succeeds at the limit"
        );
    }

    #[test]
    fn concurrent_companion_writers_cannot_exceed_the_ime_limit() {
        use std::sync::{Arc, Barrier};

        let db = TempDb::new("concurrent-limit");
        let mut conn = open(&db.0).unwrap();
        let transaction = conn.transaction().unwrap();
        for i in 0..(MAX_PERSONAL_WORDS - 1) {
            let word = format!("方{}", char::from_u32(0x4E00 + i as u32).unwrap());
            transaction.execute(
                "INSERT INTO personal_words(text, spelling) VALUES(?1, 'fang cun')",
                params![word],
            ).unwrap();
        }
        transaction.execute(
            "INSERT INTO user_freq(text, count, updatedAt) VALUES('原学习', 7, 123)", [],
        ).unwrap();
        transaction.commit().unwrap();
        drop(conn);

        let start = Arc::new(Barrier::new(3));
        let mut workers = Vec::new();
        for (text, spelling) in [("山水", "shan shui"), ("田园", "tian yuan")] {
            let path = db.0.clone();
            let start = Arc::clone(&start);
            workers.push(std::thread::spawn(move || {
                start.wait();
                add(&path, text, spelling)
            }));
        }
        start.wait();
        let results: Vec<_> = workers.into_iter().map(|worker| worker.join().unwrap()).collect();
        assert_eq!(results.iter().filter(|result| result.is_ok()).count(), 1);
        assert_eq!(results.iter().filter(|result| result.as_ref().err().map(String::as_str)
            == Some("最多保存500条，请先删除不用的词语")).count(), 1);
        let conn = open(&db.0).unwrap();
        let count: i64 = conn.query_row("SELECT COUNT(*) FROM personal_words", [], |row| row.get(0)).unwrap();
        assert_eq!(count, MAX_PERSONAL_WORDS as i64);
        let frequency: i64 = conn.query_row("SELECT count FROM user_freq WHERE text='原学习'", [], |row| row.get(0)).unwrap();
        assert_eq!(frequency, 7, "Personal edits cannot rewrite learning data");
    }

    #[test]
    fn an_unreadable_database_is_reported_without_replacing_its_contents() {
        let db = TempDb::new("invalid-database");
        std::fs::create_dir_all(db.0.parent().unwrap()).unwrap();
        let original = b"invalid user database that must be preserved";
        std::fs::write(&db.0, original).unwrap();
        assert!(list(&db.0).is_err());
        assert!(add(&db.0, "方寸", "fang cun").is_err());
        assert!(clear_learning(&db.0).is_err());
        assert_eq!(std::fs::read(&db.0).unwrap().as_slice(), original);
    }
}
