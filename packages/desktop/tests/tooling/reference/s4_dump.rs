// The Rust side of tests/tooling/cross_check.php. Appended to a scratch copy
// of crates/pam-desktop-host/src/packager.rs (never to the crate itself), it
// writes what the private helpers of the host make for the fixtures of
// $S4_DUMP_FIXTURES: the macOS and Windows installer texts, the Windows
// launcher icon resources, the PE imports of $S4_DUMP_PE, and the tool
// calls of the macOS and Windows installers with the stubs on PATH.
//
//   S4_DUMP_FIXTURES=... S4_DUMP_OUT=... S4_DUMP_PE=a.exe:b.exe PATH=<stubs> \
//     cargo test --offline -p pam-desktop-host s4_dump -- --nocapture
#[cfg(test)]
mod s4_dump {
    use super::*;
    use std::io::Write;

    fn line(out: &mut fs::File, key: &str, value: &str) {
        let entry = serde_json::json!({ "key": key, "value": value });
        writeln!(out, "{entry}").unwrap();
    }

    fn result(value: Result<(), String>) -> String {
        match value {
            Ok(()) => "ok".to_owned(),
            Err(error) => format!("error: {error}"),
        }
    }

    #[test]
    fn s4_dump() {
        let Ok(fixtures) = std::env::var("S4_DUMP_FIXTURES") else {
            return;
        };
        let fixtures = PathBuf::from(fixtures);
        let mut out = fs::File::create(std::env::var("S4_DUMP_OUT").unwrap()).unwrap();
        let mut names: Vec<_> = fs::read_dir(fixtures.join("apps"))
            .unwrap()
            .map(|entry| entry.unwrap().file_name().into_string().unwrap())
            .collect();
        names.sort();
        for name in &names {
            let root = fixtures.join("apps").join(name);
            let application = match Manifest::read(&root).and_then(|manifest| manifest.application()) {
                Ok(application) => application,
                Err(error) => {
                    line(&mut out, &format!("{name}/error"), &error);
                    continue;
                }
            };
            let artifact = ArtifactNames::new(&application).unwrap();
            line(&mut out, &format!("{name}/plist"), &macos_info_plist(&application, &artifact.executable, "AppIcon.png"));
            line(&mut out, &format!("{name}/appx"), &windows_appx_manifest(&application, &artifact, "CN=Pam Test, O=Example"));
            line(&mut out, &format!("{name}/wix"), &windows_wix_source(Path::new(r"C:\Users\me\bundle"), &application, &artifact));
            line(&mut out, &format!("{name}/guid"), &deterministic_windows_guid(&application.identifier));
            line(&mut out, &format!("{name}/desktop"), &desktop_entry(&application, "/opt/app/bin/app"));
        }
        for version in ["1.4.2-rc.3", "2", "1.2.3", "1.99999.0", "0001.02", "", "v", "1..2", "99999999999999999999.1", "3.65535.65536"] {
            for parts in [3, 4] {
                line(&mut out, &format!("numeric/{version}/{parts}"), &numeric_version(version, parts));
            }
        }
        line(&mut out, "icon-script/launcher", &windows_icon_script(&LAUNCHER_ICON_SIZES));
        line(&mut out, "icon-script/assets", &windows_icon_script(&[("StoreLogo.png", 50), ("Square44x44Logo.png", 44), ("Square150x150Logo.png", 150)]));
        for xml in ["a&b<c>\"d'e", "plain"] {
            line(&mut out, &format!("xml/{xml}"), &xml_escape(xml));
        }
        let mut pngs: Vec<_> = fs::read_dir(fixtures.join("png"))
            .unwrap()
            .map(|entry| entry.unwrap().path())
            .collect();
        pngs.sort();
        for png in &pngs {
            let image = fs::read(png).unwrap();
            let name = png.file_name().unwrap().to_str().unwrap();
            let value = match crate::launcher_icon::icon_resources(&[image.clone(), image]) {
                Ok(resources) => format!("{} {:?}", hex(&resources.group), resources.images.iter().map(|(id, data)| (*id, data.len())).collect::<Vec<_>>()),
                Err(error) => format!("error: {error}"),
            };
            line(&mut out, &format!("icon/{name}"), &value);
        }
        line(&mut out, "icon/none", &format!("{:?}", crate::launcher_icon::icon_resources(&[]).err()));
        for image in std::env::var("S4_DUMP_PE").unwrap_or_default().split(':').filter(|path| !path.is_empty()) {
            let path = Path::new(image);
            let imports = crate::pe::imports(&fs::read(path).unwrap());
            line(&mut out, &format!("pe/{image}/imports"), &format!("{imports:?}"));
            let directory = path.parent().unwrap();
            line(&mut out, &format!("pe/{image}/needed"), &format!("{:?}", crate::pe::needed_libraries(directory, &[path])));
            line(&mut out, &format!("pe/{image}/vc"), &format!("{:?}", crate::pe::missing_vc_runtime(directory, &[path])));
            line(&mut out, &format!("pe/{image}/misses"), &format!("{}", crate::pe::misses(directory, &[path], "WebView2Loader.DLL")));
        }

        // The installers of macOS and Windows, with every tool a stub.
        let root = fixtures.join("apps").join(&names[0]);
        let application = Manifest::read(&root).unwrap().application().unwrap();
        let artifact = ArtifactNames::new(&application).unwrap();
        let system = SystemDependencies { debian: Vec::new(), rpm: Vec::new() };
        let workspace = fixtures.join("workspace");
        for sign in [false, true] {
            for (format, run) in [
                ("dmg", create_dmg_package as fn(&PackageContext<'_>, &Path) -> Result<(), String>),
                ("pkg", create_pkg_package),
                ("msix", create_msix_package),
                ("msi", create_msi_package),
            ] {
                let _ = fs::remove_dir_all(&workspace);
                let bundle = workspace.join(&artifact.bundle);
                fs::create_dir_all(bundle.join("bin")).unwrap();
                fs::create_dir_all(bundle.join("runtime/php/bin")).unwrap();
                fs::write(bundle.join("bin/app.exe"), "exe").unwrap();
                fs::write(bundle.join("runtime/php/bin/php8.dll"), "dll").unwrap();
                fs::write(bundle.join("runtime/php/bin/php"), "php").unwrap();
                fs::write(bundle.join("manifest.json"), "{}").unwrap();
                let icon = root.join("icon.png");
                let package = PackageContext {
                    workspace: &workspace,
                    bundle: &bundle,
                    application: &application,
                    names: &artifact,
                    icon: &icon,
                    system: &system,
                    sign,
                };
                let output = workspace.join(format!("out.{format}"));
                line(&mut out, &format!("package/{format}/{sign}"), &result(run(&package, &output)));
                if sign {
                    line(&mut out, &format!("package/{format}/sign-mac"), &result(sign_macos_bundle_binaries(&bundle)));
                    line(&mut out, &format!("package/{format}/sign-windows"), &result(sign_windows_bundle(&bundle)));
                }
            }
        }
        let _ = fs::remove_dir_all(&workspace);
    }
}
