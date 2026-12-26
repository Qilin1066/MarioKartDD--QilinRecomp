#!/usr/bin/env python3
"""Run Android launcher and touch models, troubleshooting and save export on a desktop JVM."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--javac', default='javac')
p.add_argument('--java', default='java')
a=p.parse_args()
root=Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run([a.javac,'-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/TouchLayout.java'),
                    str(root/'tools/tests/android/TouchLayoutTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.TouchLayoutTest'],check=True)
    # The troubleshooting log's plain-Java part (AppLog.java is its Android side).
    # These production classes must also compile with the APK's Java 8 source target.
    subprocess.run([a.javac,'--release','8','-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/Troubleshooting.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/LostSource.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/NativeBuildTools.java')],check=True)
    subprocess.run([a.javac,'-encoding','UTF-8','-cp',tmp,'-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/LauncherPresentation.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/GameBackInput.java'),
                    str(root/'tools/tests/android/LauncherPresentationTest.java'),
                    str(root/'tools/tests/android/TroubleshootingTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.TroubleshootingTest'],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.LauncherPresentationTest'],check=True)
    # The phone's own side: the display's rate, and the app's texts in each language.
    source=root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd'
    subprocess.run([a.javac,'--release','8','-encoding','UTF-8','-cp',tmp,'-d',tmp,str(source/'PhoneRules.java'),str(source/'Say.java')],check=True)
    subprocess.run([a.javac,'-encoding','UTF-8','-cp',tmp,'-d',tmp,str(root/'tools/tests/android/PhoneRulesTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.PhoneRulesTest'],check=True)
    # Every text the screens say has its line in Say's table.
    say=(source/'Say.java').read_text(encoding='utf-8')
    for file in source.glob('*.java'):
        text=file.read_text(encoding='utf-8')
        for call in re.finditer(r'Say\.text\(((?:[^()"]|"(?:[^"\\\\]|\\\\.)*")*)\)',text):
            for literal in re.findall(r'"((?:[^"\\]|\\.)+)"',call[1]):
                if file.name != 'Say.java' and '{"'+literal+'"' not in say and not literal.startswith((" MB)","settings are kept")) and "are taken off this device" not in literal:
                    raise SystemExit(f'{file.name}: no translations for "{literal}"')
    # Export saves' zip (SaveExport.java), and Import saves (SaveImport.java).
    subprocess.run([a.javac,'-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/SaveExport.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/SaveImport.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/WholeZip.java'),
                    str(root/'tools/tests/android/SaveExportTest.java'),
                    str(root/'tools/tests/android/SaveImportTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.SaveExportTest'],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.SaveImportTest'],check=True)
    # A card or drive taken out, told as that (LostSource).
    subprocess.run([a.javac,'--release','8','-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/LostSource.java'),
                    str(root/'tools/tests/android/LostSourceTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.LostSourceTest'],check=True)
    # What a power cut or a program Android ends would spoil (Durable, WorkNote).
    subprocess.run([a.javac,'-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/Durable.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd/WorkNote.java'),
                    str(root/'tools/tests/android/DurableTest.java')],check=True)
    subprocess.run([a.java,'-Dqilin.pause=1','-cp',tmp,'io.github.qilin1066.mkdd.DurableTest'],check=True)
    # What is compiled already and stays for the next update, and how many files are compiled at once.
    names=('ObjectCache','ObjectKeys','CompileRoom')
    subprocess.run([a.javac,'-encoding','UTF-8','-d',tmp,
                    *(str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/mkdd'/(n+'.java')) for n in names),
                    *(str(root/'tools/tests/android'/(n+'Test.java')) for n in names)],check=True)
    for n in names: subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.mkdd.'+n+'Test'],check=True)
