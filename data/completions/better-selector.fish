# fish completion for better-selector
complete -c better-selector -f
complete -c better-selector -s d -l daemon -d 'Run the background part'
complete -c better-selector -s s -l status -d 'Show what the daemon knows'
complete -c better-selector -s b -l bindings -d 'List the remembered sources'
complete -c better-selector -s f -l forget -x -a "(better-selector --bindings 2>/dev/null | awk 'NR>1 {print \$1}')" -d 'Forget a remembered source'
complete -c better-selector -s l -l list -d 'Print the screens, windows and workspaces the picker would offer'
complete -c better-selector -l screenshot -r -F -d 'Render the picker with sample data to a PNG file'
complete -c better-selector -l allow-token -d 'Accepted for xdph, restoring is on by default'
complete -c better-selector -s v -l version -d 'Show the version'
complete -c better-selector -s h -l help -d 'Show help'
complete -c better-selector -s w -l wlr -d 'Be the chooser of xdg-desktop-portal-wlr'
