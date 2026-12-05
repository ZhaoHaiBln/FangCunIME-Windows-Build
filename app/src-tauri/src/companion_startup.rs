//! Duplicate launches only select a window; they never open a second shared store.
use fs2::FileExt;
use std::{
    fs::{self, File, OpenOptions},
    path::Path,
};

#[derive(Debug, PartialEq, Eq)]
pub enum LaunchTarget {
    Settings,
    Clipboard,
    Tray,
}

pub fn launch_target(args: &[String]) -> LaunchTarget {
    if args.iter().skip(1).any(|a| a == "--clipboard") {
        LaunchTarget::Clipboard
    } else if args.iter().skip(1).any(|a| a == "--tray") {
        LaunchTarget::Tray
    } else {
        LaunchTarget::Settings
    }
}

pub const OWNER_BUSY: &str =
    "另一个方寸进程正在管理共享，请从系统托盘打开设置；若旧版仍在运行，请从托盘退出旧版后重新打开";
pub const OWNER_DIRECTORY: &str = "无法创建共享目录，请检查当前用户的 FangCunIME 数据目录权限";
pub const OWNER_OPEN: &str = "无法打开共享锁文件，请检查当前用户的数据目录权限及安全软件拦截";
pub const OWNER_LOCK: &str = "无法锁定共享资料，请检查数据目录是否支持文件锁及安全软件拦截";

pub fn acquire_share_owner(directory: &Path) -> Result<File, &'static str> {
    fs::create_dir_all(directory).map_err(|_| OWNER_DIRECTORY)?;
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(directory.join("clipboard-share-v1.lock"))
        .map_err(|_| OWNER_OPEN)?;
    file.try_lock_exclusive().map_err(|error| {
        if error.raw_os_error() == fs2::lock_contended_error().raw_os_error() {
            OWNER_BUSY
        } else {
            OWNER_LOCK
        }
    })?;
    Ok(file)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::time::{SystemTime, UNIX_EPOCH};

    fn directory() -> std::path::PathBuf {
        // Windows clock precision can give parallel tests the same timestamp.
        static NEXT: AtomicU64 = AtomicU64::new(0);
        std::env::temp_dir().join(format!(
            "fangcun-owner-{}-{}-{}",
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ))
    }

    #[test]
    fn shortcuts_select_the_existing_window_without_interpreting_arbitrary_arguments() {
        for (args, expected) in [
            (vec!["app"], LaunchTarget::Settings),
            (vec!["app", "--tray"], LaunchTarget::Tray),
            (vec!["app", "--clipboard"], LaunchTarget::Clipboard),
            (
                vec!["app", "--tray", "--clipboard"],
                LaunchTarget::Clipboard,
            ),
            (vec!["--tray"], LaunchTarget::Settings),
            (vec!["app", "--unknown"], LaunchTarget::Settings),
        ] {
            assert_eq!(
                launch_target(&args.into_iter().map(String::from).collect::<Vec<_>>()),
                expected
            );
        }
    }

    #[test]
    fn competing_owner_is_rejected_and_os_releases_lock_without_deleting_the_file() {
        let dir = directory();
        let first = acquire_share_owner(&dir).unwrap();
        assert_eq!(acquire_share_owner(&dir).unwrap_err(), OWNER_BUSY);
        drop(first);
        assert!(dir.join("clipboard-share-v1.lock").exists());
        drop(acquire_share_owner(&dir).unwrap());
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn invalid_directory_and_lock_path_have_distinct_actionable_errors() {
        let dir = directory();
        fs::write(&dir, "occupied path").unwrap();
        assert_eq!(acquire_share_owner(&dir).unwrap_err(), OWNER_DIRECTORY);
        fs::remove_file(&dir).unwrap();
        fs::create_dir_all(dir.join("clipboard-share-v1.lock")).unwrap();
        assert_eq!(acquire_share_owner(&dir).unwrap_err(), OWNER_OPEN);
        fs::remove_dir_all(dir).unwrap();
    }
}
