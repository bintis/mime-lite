"""Write an independent deterministic ZIP fixture for the Shell folder test."""
import sys
from pathlib import Path
from zipfile import ZipFile

output = Path(sys.argv[1])
with ZipFile(output / "batch9-zip-names.zip", "w") as archive:
    archive.writestr("Note.txt", b"registered extension\n")
    archive.writestr("Unknown.mime9none", b"unregistered extension\n")
    archive.writestr("Records.txt/", b"")
    archive.writestr("Records.txt/Résumé.txt", b"nested Unicode entry\n")
