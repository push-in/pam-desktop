// Appended to runtime_install.rs by build.rs.
pub fn affirmative(answer: &str) -> bool {
    super::affirmative(answer)
}

pub fn check_identity(directory: &std::path::Path, release: &str) -> Result<(), String> {
    super::check_identity(directory, release)
}
