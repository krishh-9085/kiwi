Set fso = CreateObject("Scripting.FileSystemObject")
Set shell = CreateObject("WScript.Shell")
dir = fso.GetParentFolderName(WScript.ScriptFullName)

pythonwExe = "pythonw.exe"
If fso.FileExists("C:\Python315\pythonw.exe") Then
  pythonwExe = """C:\Python315\pythonw.exe"""
End If

cmd = pythonwExe & " """ & dir & "\kiwi_music_server.py"""
shell.CurrentDirectory = dir
shell.Run cmd, 0, False
