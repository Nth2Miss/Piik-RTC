export function quotePowerShell(value) {
  return "'" + value.replaceAll("'", "''") + "'";
}

export function windowsArchiveCommand(command) {
  return "$ErrorActionPreference = 'Stop'; " +
    'Import-Module -Name "$PSHOME\\Modules\\Microsoft.PowerShell.Archive\\Microsoft.PowerShell.Archive.psd1" -Force; ' + command;
}
