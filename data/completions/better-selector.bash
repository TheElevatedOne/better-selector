# bash completion for better-selector

_better_selector()
{
    local cur prev
    cur=${COMP_WORDS[COMP_CWORD]}
    prev=${COMP_WORDS[COMP_CWORD-1]}
    case $prev in
        -f|--forget)
            COMPREPLY=($(compgen -W "$(better-selector --bindings 2>/dev/null | awk 'NR>1 {print $1}')" -- "$cur"))
            return ;;
        --screenshot)
            compopt -o filenames 2>/dev/null
            COMPREPLY=($(compgen -f -- "$cur"))
            return ;;
    esac
    COMPREPLY=($(compgen -W '-w --wlr -d --daemon -s --status -b --bindings -f --forget -l --list --screenshot --allow-token -v --version -h --help' -- "$cur"))
}
complete -F _better_selector better-selector
