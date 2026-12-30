fn main() {
    // The game folder can contain ReShade's dxgi.dll and Localify's version.dll.
    // Resolve the picker's Windows imports from System32 instead.
    println!("cargo:rustc-link-arg=/DEPENDENTLOADFLAG:0x800");
}
