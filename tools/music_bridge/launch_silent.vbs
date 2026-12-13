Set fso = CreateObject("Scripting.FileSystemObject")
Set shell = CreateObject("WScript.Shell")
dir = fso.GetParentFolderName(WScript.ScriptFullName)
cmd = "pythonw """ & dir & "\kiwi_music_server.py"""
shell.CurrentDirectory = dir
shell.Run cmd, 0, False
