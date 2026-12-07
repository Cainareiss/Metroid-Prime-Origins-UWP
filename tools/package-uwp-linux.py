#!/usr/bin/env python3
"""Package and locally sign the experimental Metroid UWP build.

Run inside dev-ports after build-uwp-linux.py. This validates MSIX structure
and its development signature; it does not execute the application on Windows
or Xbox, install trust, or deploy anything.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile


ROOT = Path(__file__).resolve().parents[1]
TOOLS = Path(os.environ.get("METROID_CROSS_TOOLS", ROOT / "build-uwp-deps/cross-tools"))
SYSROOT = Path(os.environ.get("METROID_CROSS_TOOLCHAIN", ROOT / "build-uwp-deps/cross-toolchain"))
SDL_ROOT = ROOT / "build-uwp-deps/SDL3-UWP-3.4.20"
MESA_ROOT = ROOT / "build-uwp-deps/Mesa-UWP-26.2.2"
BUILD = ROOT / "build-uwp-linux"
DEPS = ROOT / "build-uwp-deps"
DEFAULT_DXIL = Path(os.environ.get("METROID_DXIL", DEPS / "dxil.dll"))
DEFAULT_DXCOMPILER = Path(os.environ.get("METROID_DXCOMPILER", DEPS / "dxcompiler.dll"))
MANIFEST_NS = "http://schemas.microsoft.com/appx/manifest/foundation/windows10"
PUBLISHER = "CN=MetroidPrimeOrigins.UWP.Dev"
VCLIBS_NAME = "Microsoft.VCLibs.140.00"
VCLIBS_PUBLISHER = "CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US"
ET.register_namespace("", MANIFEST_NS)
ET.register_namespace("uap", "http://schemas.microsoft.com/appx/manifest/uap/windows10")
ET.register_namespace("rescap", "http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities")


def sha256(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(command, log_path, cwd=ROOT):
    with Path(log_path).open("wb") as stream:
        subprocess.run([str(item) for item in command], cwd=cwd,
                       stdout=stream, stderr=subprocess.STDOUT, check=True)


def verify_pe(path, require_appcontainer=False):
    data = Path(path).read_bytes()
    if len(data) < 128 or data[:2] != b"MZ":
        raise ValueError(f"Not a Windows PE image: {path}")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError(f"Malformed PE image: {path}")
    machine = struct.unpack_from("<H", data, pe + 4)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    if machine != 0x8664 or magic != 0x20B:
        raise ValueError(f"Expected x64 PE32+: {path}")
    if require_appcontainer:
        subsystem, flags = struct.unpack_from("<HH", data, optional + 68)
        if subsystem != 2 or not flags & 0x1000:
            raise ValueError("Application executable is not Windows GUI AppContainer")
    return data


def make_certificate(signing, logs):
    signing.mkdir(parents=True, exist_ok=True)
    signing.chmod(0o700)
    key = signing / "MetroidPrimeOrigins-development.key.pem"
    cert = signing / "MetroidPrimeOrigins-development.cert.pem"
    if key.exists() != cert.exists():
        raise ValueError("Incomplete signing identity; recover the matching key/certificate pair")
    if not key.exists():
        previous_umask = os.umask(0o077)
        try:
            run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-sha256",
                 "-nodes", "-keyout", key, "-out", cert, "-days", "365",
                 "-subj", "/" + PUBLISHER,
                 "-addext", "basicConstraints=critical,CA:FALSE",
                 "-addext", "keyUsage=critical,digitalSignature",
                 "-addext", "extendedKeyUsage=codeSigning"],
                logs / "certificate-generation.log")
        finally:
            os.umask(previous_umask)
    key.chmod(0o600)
    subject = subprocess.check_output(
        ["openssl", "x509", "-in", str(cert), "-subject", "-nameopt", "RFC2253", "-noout"],
        text=True).strip()
    if subject != "subject=" + PUBLISHER:
        raise ValueError("Signing certificate subject does not match AppxManifest Publisher")
    return key, cert


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=BUILD / "MSIX")
    parser.add_argument("--executable", type=Path, default=BUILD / "MetroidPrimeOrigins.exe")
    parser.add_argument("--sdl-root", type=Path, default=SDL_ROOT)
    parser.add_argument("--mesa-root", type=Path, default=MESA_ROOT)
    parser.add_argument("--dxil", type=Path, default=DEFAULT_DXIL,
                        help="Windows SDK DXIL runtime required by Mesa-UWP")
    parser.add_argument("--dxcompiler", type=Path, default=DEFAULT_DXCOMPILER,
                        help="Windows SDK DirectX Shader Compiler runtime required by Mesa-UWP")
    parser.add_argument("--vclibs", type=Path,
                        default=SYSROOT / "vclibs/Microsoft.VCLibs.x64.14.00.appx")
    args = parser.parse_args()
    makemsix = TOOLS / "msix-build/bin/makemsix"
    signer = shutil.which("osslsigncode")
    for tool in (makemsix, args.executable, args.vclibs,
                 args.sdl_root / "bin/SDL3.dll", args.mesa_root / "bin/opengl32.dll",
                 args.mesa_root / "bin/z-1.dll", args.dxil, args.dxcompiler):
        if not Path(tool).is_file():
            parser.error(f"Missing packaging input: {tool}")
    if not signer:
        parser.error("osslsigncode is not available; run this script in dev-ports")
    cache = (TOOLS / "msix-build/CMakeCache.txt").read_text(encoding="utf-8")
    if "USE_VALIDATION_PARSER:BOOL=ON" not in cache or "MSIX_PACK:BOOL=ON" not in cache:
        parser.error("makemsix must include MSIX_PACK and its validation parser")
    verify_pe(args.executable, require_appcontainer=True)
    verify_pe(args.dxil)
    verify_pe(args.dxcompiler)

    manifest_path = ROOT / "packaging/uwp/Package.appxmanifest"
    manifest = ET.parse(manifest_path)
    identity = manifest.getroot().find(f"{{{MANIFEST_NS}}}Identity")
    if identity is None or identity.get("Publisher") != PUBLISHER:
        raise ValueError("Unexpected package identity or Publisher")
    app = manifest.getroot().find(f"{{{MANIFEST_NS}}}Applications/{{{MANIFEST_NS}}}Application")
    if app is None or app.get("Executable") != "MetroidPrimeOrigins.exe":
        raise ValueError("Manifest executable does not match the UWP host")

    with zipfile.ZipFile(args.vclibs) as archive:
        vclibs_manifest = ET.fromstring(archive.read("AppxManifest.xml"))
    vclibs_identity = vclibs_manifest.find(f"{{{MANIFEST_NS}}}Identity")
    if (vclibs_identity is None or vclibs_identity.get("Name") != VCLIBS_NAME or
            vclibs_identity.get("ProcessorArchitecture") != "x64" or
            vclibs_identity.get("Publisher") != VCLIBS_PUBLISHER):
        raise ValueError("Expected official Microsoft VCLibs UWP x64 framework")
    dependencies = manifest.getroot().find(f"{{{MANIFEST_NS}}}Dependencies")
    for item in list(dependencies):
        if item.tag == f"{{{MANIFEST_NS}}}PackageDependency" and item.get("Name") == VCLIBS_NAME:
            dependencies.remove(item)
    ET.SubElement(dependencies, f"{{{MANIFEST_NS}}}PackageDependency", {
        "Name": VCLIBS_NAME,
        "Publisher": vclibs_identity.get("Publisher"),
        "MinVersion": vclibs_identity.get("Version"),
    })

    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    logs = BUILD / "package-logs"
    logs.mkdir(parents=True, exist_ok=True)
    key, cert = make_certificate(BUILD / "signing", logs)
    package_name = f"MetroidPrimeOrigins-UWP_{identity.get('Version')}_x64_experimental.msix"
    game = ROOT / "game"
    required_game_files = (
        "data.win", "gamecontrollerdb.txt", "controllerblacklist.csv",
        "controllertypes.csv", "options.ini",
    )
    for relative in required_game_files:
        if not (game / relative).is_file():
            raise ValueError(f"Required game payload is missing: {game / relative}")
    mesa_dll_names = (
        "opengl32.dll", "libgallium_wgl.dll", "z-1.dll",
        "libEGL.dll", "libGLESv2.dll", "libGLESv1_CM.dll",
    )
    for name in mesa_dll_names:
        if not (args.mesa_root / "bin" / name).is_file():
            raise ValueError(f"Required Mesa UWP DLL is missing: {name}")

    with tempfile.TemporaryDirectory(prefix="package-", dir=BUILD) as temporary:
        work = Path(temporary)
        layout = work / "layout"
        assets = layout / "Assets"
        assets.mkdir(parents=True)
        branding = ROOT / "assets/branding/package"
        for name in ("Square44x44Logo.png", "Square150x150Logo.png",
                     "Wide310x150Logo.png", "StoreLogo.png"):
            shutil.copy2(branding / name, assets / name)

        executable = layout / "MetroidPrimeOrigins.exe"
        shutil.copy2(args.executable, executable)
        shutil.copy2(args.sdl_root / "bin/SDL3.dll", layout / "SDL3.dll")
        for name in mesa_dll_names:
            shutil.copy2(args.mesa_root / "bin" / name, layout / name)
        # Mesa's z-1.dll has hard imports for DXIL.dll and dxcompiler.dll.
        # Omitting these lets the MSIX install but makes OpenGL startup fail on Xbox.
        shutil.copy2(args.dxil, layout / "dxil.dll")
        shutil.copy2(args.dxcompiler, layout / "dxcompiler.dll")
        for relative in required_game_files:
            shutil.copy2(game / relative, layout / relative)
        shutil.copytree(game / "BGM", layout / "BGM")
        notices = layout / "Notices"
        notices.mkdir()
        for name in ("licenses.txt", "input_license.txt", "scribble_license.txt",
                     "sdl2.txt", "1.1.2 CHANGELOG.txt"):
            if (game / name).is_file():
                shutil.copy2(game / name, notices / name)
        sdl_license = args.sdl_root / "licenses/SDL3/LICENSE.txt"
        mesa_licenses = DEPS / "licenses/Mesa-UWP-26.2.2"
        if not sdl_license.is_file() or not mesa_licenses.is_dir():
            raise ValueError("Run tools/prepare-uwp-deps.py first to fetch upstream license notices")
        shutil.copy2(sdl_license, notices / "SDL3-LICENSE.txt")
        for license_path in sorted(mesa_licenses.glob("*.txt")):
            shutil.copy2(license_path, notices / license_path.name)
        (notices / "UWP-THIRD-PARTY.txt").write_text(
            "SDL3-UWP 3.4.20: https://github.com/XboxEmulationHub/SDL3-uwp\n"
            "Mesa-UWP 26.2.2: https://github.com/XboxEmulationHub/mesa-uwp\n"
            "See SDL3-LICENSE.txt and the Mesa license texts in this folder.\n",
            encoding="utf-8")
        manifest.write(layout / "AppxManifest.xml", encoding="utf-8", xml_declaration=True)

        unsigned = work / "unsigned.msix"
        signed = work / package_name
        run([makemsix, "pack", "-d", layout, "-p", unsigned], logs / "pack.log")
        run([signer, "sign", "-certs", cert, "-key", key, "-h", "sha256",
             "-n", "Metroid Prime Origins UWP experimental", "-in", unsigned,
             "-out", signed], logs / "sign.log")
        run([signer, "verify", "-CAfile", cert, "-in", signed],
            logs / "signature-validation.log")
        run([makemsix, "unpack", "-p", signed, "-d", work / "verified-app", "-ac"],
            logs / "package-validation.log")
        final_package = output / package_name
        os.replace(signed, final_package)

    public_cert = output / "MetroidPrimeOrigins-development.cer"
    run(["openssl", "x509", "-in", cert, "-outform", "DER", "-out", public_cert],
        logs / "export-public-cert.log")
    dependency_output = output / "Dependencies/x64/Microsoft.VCLibs.x64.14.00.appx"
    dependency_output.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(args.vclibs, dependency_output)

    payload_hashes = {
        "executable": sha256(args.executable),
            "sdl3": sha256(args.sdl_root / "bin/SDL3.dll"),
            "mesa": {name: sha256(args.mesa_root / "bin" / name) for name in mesa_dll_names},
            "mesaShaderRuntime": {
                "dxil.dll": sha256(args.dxil),
                "dxcompiler.dll": sha256(args.dxcompiler),
            },
        "dataWin": sha256(game / "data.win"),
        "package": sha256(final_package),
        "vclibs": sha256(dependency_output),
    }
    report = {
        "package": package_name,
        "packageSha256": payload_hashes["package"],
        "signatureVerified": True,
        "manifestAndArchiveValidated": True,
        "architecture": "x64",
        "appContainer": True,
        "sdl": "SDL3-UWP 3.4.20",
        "graphics": "Mesa-UWP 26.2.2 OpenGL/WGL runtime",
        "mesaShaderRuntime": ["dxil.dll", "dxcompiler.dll"],
        "restrictedCapabilities": ["codeGeneration", "expandedResources"],
        "gamePayload": "data.win + external BGM + controller configuration",
        "bgmFiles": sum(1 for path in (game / "BGM").glob("*") if path.is_file()),
        "bgmBytes": sum(path.stat().st_size for path in (game / "BGM").glob("*") if path.is_file()),
        "windowsOrXboxExecuted": False,
        "hashes": payload_hashes,
        "thirdPartyLicenseFiles": ["SDL3-LICENSE.txt"] +
            sorted(path.name for path in mesa_licenses.glob("*.txt")),
        "logs": str(logs),
    }
    (output / "package-report.json").write_text(json.dumps(report, indent=2) + "\n")
    payloads = [final_package, public_cert, dependency_output]
    (output / "SHA256SUMS.txt").write_text("".join(
        f"{sha256(path)}  {path.relative_to(output).as_posix()}\n" for path in payloads))
    (output / "LEIA-ME.txt").write_text(
        "METROID PRIME ORIGINS — PACOTE UWP EXPERIMENTAL\n\n"
        "O pacote e a assinatura foram validados no Linux; o executável ainda não foi iniciado no Windows nem no Xbox.\n"
        "Instale primeiro Dependencies/x64/Microsoft.VCLibs.x64.14.00.appx, depois importe o certificado .cer como confiável no Dev Mode e instale o MSIX.\n"
        "O pacote contém data.win, trilhas externas BGM, SDL3-UWP, Mesa-UWP e os runtimes de shader DXIL. Declara codeGeneration para o compilador de shaders Mesa e expandedResources para o modo Game do Xbox. Dados de save usam o armazenamento local do aplicativo.\n"
        "Se a ativação falhar, recolha o relatório de instalação do Device Portal; se abrir sem imagem, o primeiro suspeito é a camada OpenGL/Mesa.\n",
        encoding="utf-8")
    print(f"MSIX assinado e validado: {final_package}")
    print(f"SHA256: {payload_hashes['package']}")
    print("Instalação e execução no Windows/Xbox ainda precisam de teste no dispositivo.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, zipfile.BadZipFile) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
