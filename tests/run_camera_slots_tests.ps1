$ErrorActionPreference = 'Stop'
$repository = Split-Path -Parent $PSScriptRoot
$buildDirectory = Join-Path $repository 'build'

# Reuse the generated project's compiler and dependency settings.
[xml]$project = Get-Content -LiteralPath (Join-Path $buildDirectory 'ImasSCSP-localify.vcxproj')
$namespace = New-Object System.Xml.XmlNamespaceManager($project.NameTable)
$namespace.AddNamespace('p', $project.DocumentElement.NamespaceURI)
foreach ($group in @($project.SelectNodes('/p:Project/p:ItemGroup[not(p:ProjectConfiguration)]', $namespace))) {
    [void]$group.ParentNode.RemoveChild($group)
}
foreach ($node in $project.SelectNodes('//p:ConfigurationType', $namespace)) { $node.InnerText = 'Application' }
foreach ($node in $project.SelectNodes('//p:TargetName', $namespace)) { $node.InnerText = 'camera_slots_test' }
foreach ($node in $project.SelectNodes('//p:TargetExt', $namespace)) { $node.InnerText = '.exe' }
foreach ($node in $project.SelectNodes('//p:IntDir', $namespace)) { $node.InnerText = 'obj\camera_slots_test\' }
foreach ($node in $project.SelectNodes('//p:OutDir', $namespace)) { $node.InnerText = 'bin\camera_slots_test\' }
foreach ($node in $project.SelectNodes('//p:SubSystem', $namespace)) { $node.InnerText = 'Console' }
foreach ($node in @($project.SelectNodes('//p:ModuleDefinitionFile | //p:ImportLibrary', $namespace))) {
    [void]$node.ParentNode.RemoveChild($node)
}
$sources = $project.CreateElement('ItemGroup', $project.DocumentElement.NamespaceURI)
foreach ($source in @('..\tests\camera_slots_test.cpp', '..\src\camera\cameraMotion.cpp')) {
    $item = $project.CreateElement('ClCompile', $project.DocumentElement.NamespaceURI)
    $item.SetAttribute('Include', $source)
    [void]$sources.AppendChild($item)
}
[void]$project.DocumentElement.AppendChild($sources)
$project.Save((Join-Path $buildDirectory 'camera_slots_test.vcxproj'))

$msbuild = 'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe'
$tempDirectory = [System.IO.Path]::GetTempPath()
$process = Start-Process -FilePath $msbuild -WorkingDirectory $buildDirectory -NoNewWindow -PassThru `
    -ArgumentList @('camera_slots_test.vcxproj', '-m:1', '-nr:false', '-p:Configuration=Release', '-p:Platform=x64', '-v:minimal') `
    -Environment @{ Path = $env:Path; TEMP = $tempDirectory; TMP = $tempDirectory }
if (-not $process.WaitForExit(60000)) { Stop-Process -Id $process.Id -Force; throw 'Test build timed out.' }
if ($process.ExitCode -ne 0) { throw "Test build failed: $($process.ExitCode)" }
& (Join-Path $buildDirectory 'bin\camera_slots_test\camera_slots_test.exe')
if ($LASTEXITCODE -ne 0) { throw "Camera slot checks failed: $LASTEXITCODE" }
