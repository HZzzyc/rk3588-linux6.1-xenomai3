case ":$PATH:" in
  *:/usr/xenomai/bin:*) ;;
  *) PATH="/usr/xenomai/bin:/usr/xenomai/sbin:$PATH" ;;
esac
export PATH
