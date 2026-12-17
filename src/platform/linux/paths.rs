use std::{
    env, fs,
    io::{self, Write},
    os::unix::fs::OpenOptionsExt,
    path::{Path, PathBuf},
};

fn xdg(key: &str, fallback: &str) -> io::Result<PathBuf> {
    let absolute = |name| {
        env::var_os(name)
            .map(PathBuf::from)
            .filter(|p| p.is_absolute())
    };
    absolute(key)
        .or_else(|| absolute("HOME").map(|dir| dir.join(fallback)))
        .ok_or_else(|| io::Error::other("HOME is unavailable"))
}
pub fn config() -> io::Result<PathBuf> {
    Ok(xdg("XDG_CONFIG_HOME", ".config")?.join("dictation_hotkey/config.json"))
}
pub fn spool() -> io::Result<PathBuf> {
    Ok(xdg("XDG_CACHE_HOME", ".cache")?.join("dictation_hotkey/spool"))
}

const HEADER: &str = "[Desktop Entry]\nType=Application\nName=Dictation Hotkey\n";
fn entry(exe: &Path) -> io::Result<String> {
    let name = exe
        .to_str()
        .filter(|s| !s.chars().any(char::is_control))
        .ok_or_else(|| io::Error::other("unsupported autostart path"))?;
    // Exec is first unescaped as a desktop string, then parsed as a command.
    let mut quoted = String::new();
    for c in name.chars() {
        match c {
            '%' => quoted.push('%'),
            '\\' => quoted.push_str(r"\\\"),
            '"' | '`' | '$' => quoted.push_str(r"\\"),
            _ => (),
        }
        quoted.push(c);
    }
    Ok(format!("{HEADER}Exec=\"{quoted}\" --background\n"))
}

// Only touch our own entry on explicit changes. Keep the original until the
// config save commits so rollback never has to reconstruct a user's shortcut.
pub(crate) fn save(
    next: &crate::config::Config,
    old: &crate::config::Config,
    path: &Path,
) -> io::Result<()> {
    let enabled = next.boolean("start_at_login");
    if enabled == old.boolean("start_at_login") || Path::new("/.flatpak-info").exists() {
        return next.save(path);
    }
    let dir = xdg("XDG_CONFIG_HOME", ".config")?.join("autostart");
    change_login(&dir, enabled, || next.save(path))
}
fn change_login(
    dir: &Path,
    enabled: bool,
    commit: impl FnOnce() -> io::Result<()>,
) -> io::Result<()> {
    fs::create_dir_all(dir)?;
    let target = dir.join("io.github.ulex.DictationHotkey.desktop");
    if target.is_dir() {
        return Err(io::Error::other("autostart entry is a directory"));
    }
    let backup = dir.join(format!(".dh-{}", crate::spool::random_name()?));
    let had_entry = match fs::rename(&target, &backup) {
        Ok(()) => true,
        Err(e) if e.kind() == io::ErrorKind::NotFound => false,
        Err(e) => return Err(e),
    };
    let mut created = false;
    let result = (|| {
        if enabled {
            let data = entry(&env::current_exe()?)?;
            let mut file = fs::OpenOptions::new()
                .create_new(true)
                .write(true)
                .mode(0o600)
                .open(&target)?;
            created = true;
            file.write_all(data.as_bytes())?;
            file.sync_all()?;
        }
        commit()
    })();
    if result.is_err() {
        if had_entry {
            fs::rename(backup, target)?;
        } else if created {
            fs::remove_file(target)?;
        }
    } else if had_entry {
        let _ = fs::remove_file(backup);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn login_escapes_exec_and_restores_original_on_failure() {
        assert!(entry(Path::new("/tmp/a b%u"))
            .unwrap()
            .contains("Exec=\"/tmp/a b%%u\" --background"));
        assert!(entry(Path::new("/tmp/a\nExec=other")).is_err());
        let dir = env::temp_dir().join(crate::spool::random_name().unwrap());
        fs::create_dir(&dir).unwrap();
        let target = dir.join("io.github.ulex.DictationHotkey.desktop");
        fs::write(&target, "original").unwrap();
        for enabled in [true, false] {
            assert!(change_login(&dir, enabled, || Err(io::Error::other("test"))).is_err());
            assert_eq!(fs::read_to_string(&target).unwrap(), "original");
        }
        change_login(&dir, false, || Ok(())).unwrap();
        assert!(!target.exists());
        fs::remove_dir(dir).unwrap();
    }
}
