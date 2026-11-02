from io import BytesIO
from django.conf import settings
from rest_framework.parsers import JSONParser
from rest_framework.exceptions import ParseError

class ObjectJSONParser(JSONParser):
    def parse(self,stream,media_type=None,parser_context=None):
        # DRF streams are not guaranteed to trigger Django request.body's
        # memory limit. Bound bytes BEFORE json.load can expand the structure.
        limit=getattr(settings,'BOOKSTORE_MAX_JSON_BYTES',512*1024)
        raw=stream.read(limit+1)
        if len(raw)>limit: raise ParseError('JSON请求超过512KiB上限。')
        try:
            data=super().parse(BytesIO(raw),media_type=media_type,parser_context=parser_context)
        except RecursionError:
            raise ParseError('JSON嵌套过深。')
        if not isinstance(data,dict): raise ParseError('JSON请求必须是对象。')
        return data
